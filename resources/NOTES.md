# P3 — Resources & Synchronization (owner notes)

## Reply to P6 (contracts v1)

**OK for v1.** No existing signature changed. `reserve_gate`, `release_gate`,
`acquire_bus`, `release_bus` keep exactly the frozen v1 signatures and return
codes (0 ok, negative errno-style error). My additions are **additive only**,
inside `resources/` — no change requested to `common/` or `core/`:

- `acquire_bus_timed(abs_timeout)` → `sem_timedwait`, returns `-ETIMEDOUT`.
- `buses_available()`, `gate_available(gate)` → introspection for tests.
- `resource_stats(out)` / `resource_stats_reset()` → lock-wait counters.

Please announce these as v1.1 if other modules want to call them. A timed
`reserve_gate` was **not** added: the gate path is non-blocking by contract
(`-ENOSPC` when full), so a timeout parameter is not needed.

I checked `resources/resources.h` and the resource list in `CONTRACTS.md`:
gates G12/G15/G18 and 5 bus permits. I kept G12 blocked at startup, TU701 → G15,
TU702 → G18 (contract lines 45 and 51), and idempotent re-reservation for a
flight, because both `core/main.c` and `core/decision.c` reserve TU701.

## Shared resources

| Resource | Count | Protection | Policy |
| --- | --- | --- | --- |
| Gates G12, G15, G18 | 3 | one `pthread_mutex_t` with `PTHREAD_PRIO_INHERIT` | G12 blocked at startup; TU701 prefers G15, TU702 prefers G18; others G12→G15→G18; same flight gets its existing gate back |
| Buses | 5 | counting `sem_t` initialized to 5 | `sem_wait` / `sem_post`, plus `sem_timedwait` variant |

## Locking, deadlock, priority inversion

- **Lock order:** `gate_mutex` → `stats_mutex` (statistics are updated while the
  gate lock is held, but `stats_mutex` is never held while waiting for a gate or
  semaphore). No API nests the gate lock with the bus semaphore, so a
  gate↔bus circular wait cannot occur. Any future multi-resource operation must
  take gates before buses, never the reverse.
- **Priority inversion:** a low-priority thread holding `gate_mutex` could delay
  a high-priority flight waiting for it (unbounded inversion with a third
  medium-priority runnable thread). `gate_mutex` and `stats_mutex` are therefore
  created with `PTHREAD_PRIO_INHERIT`: the holder temporarily inherits the
  waiter's priority. This is the standard POSIX answer to the exam question;
  `SCHED_FIFO` would additionally be needed to make the priorities real, but the
  contract uses the default scheduler, so PI is the part we can actually show.
- Timeouts on pooled buses prevent a thread from blocking forever when all five
  permits are taken.

## Build & run (Linux; the authoring Windows workspace has no C toolchain)

From the repository root, with the P6 Makefile unchanged:

```sh
make -C core                       # still builds; links the real resources.c
make -C core race-demo SYNC=0      # unsynchronized build
make -C core race-demo SYNC=1      # mutex build
./core/build/race_demo             # uses the -DSYNC value from the last build

make -C resources all              # builds both race-demo variants + bench + test
make -C resources run-test         # standalone API test: no double allocation
make -C resources run-demo         # runs SYNC=0 then SYNC=1
make -C resources run-bench        # writes results/resource_lock_wait.csv
```

`resource_test.c` checks: TU701 gets G15, a second request is idempotent,
TU702 gets G18, a third flight gets `-ENOSPC` while both are busy, releasing
frees the gate, unknown gates return `-ENOENT`, only five bus permits exist and
a sixth `acquire_bus_timed()` returns `-ETIMEDOUT`.

`resources/Makefile` links `common/log.c` so the race demo emits through
`log_event()` as required by the module definition of done. `core/Makefile`
builds `race_demo.c` alone; a weak reference to `log_event()` keeps that build
working and falls back to the dedicated CSV + stdout output.

## Expected race-demo output (proof to paste into the report)

- `SYNC=0`: both threads read `primary_busy == 0` after a barrier, sleep 300 µs
  inside the check→take window, and both write `G15`. Output:
  `G15 claims=2 G18 claims=0`, verdict `EXPECTED RESULT` (race reproduced).
- `SYNC=1`: `pthread_mutex_lock` serialises the check→take; TU701 claims G15,
  TU702 sees it busy and takes G18. Output: `G15 claims=1 G18 claims=1`,
  verdict `EXPECTED RESULT`. In this demo TU702 is deliberately staggered by
  500 µs, so its measured `lock_wait_us` is 0 — the point is mutual exclusion,
  not contention. Real contention numbers come from the benchmark below.

Evidence files: `results/resource_race.csv` (one row per claim),
`results/resource_race_summary.csv` (one row per run), plus `results/events.csv`
when built with the common logger.

## Lock-contention measurement method

`resource_bench.c` runs 8 threads × 20 000 iterations, each doing
`reserve_gate` → `release_gate` → timed `acquire_bus` → `release_bus`.
`clock_gettime(CLOCK_MONOTONIC)` wraps the blocking calls **inside** resources.c;
`resource_stats()` reports sample count, mean, and worst-case wait for the gate
mutex and the bus semaphore, plus timeout count. The CSV row is appended to
`results/resource_lock_wait.csv` (columns documented in the header).

## Measured results (Ubuntu 24.04 container, 8 threads × 20 000 iterations)

`resource_test.c`: `PASS (0 failure(s))`.
Race demo: `SYNC=0` → G15 claims=2, G18=0; `SYNC=1` → G15=1, G18=1; both runs
reported `EXPECTED RESULT` and were appended to `results/resource_race.csv`,
`results/resource_race_summary.csv` and (via `log_event`) `results/events.csv`.

`results/resource_lock_wait.csv` row:

| Metric | Value |
| --- | ---: |
| Gate mutex wait mean / max | 111.654 µs / 2030 µs (299 811 samples) |
| Bus semaphore wait mean / max | 0.102 µs / 73 µs (160 000 samples) |
| Gate reserve success / ENOSPC | 139 811 / 20 189 |
| Bus acquisitions / timeouts | 160 000 / 0 |
| `reserve_gate()` call mean / max | 121.200 µs / 2040 µs |

Interpretation for the report: the gate mutex is the real contention point
(~112 µs mean, ~2 ms worst case under 8 threads). The bus semaphore shows
almost no wait because each permit is held only for the few instructions of
`acquire_bus` → `release_bus`; a sixth waiter hitting the 20 ms deadline is
covered deterministically by `resource_test.c` (`-ETIMEDOUT`), not by this
workload. If a stronger bus-contention figure is needed, lengthen the hold time
inside `resource_bench.c` and rerun. P6 should know the race-demo rows are also
in `events.csv` (ids 30000/30001) since that file is shared.
