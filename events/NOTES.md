# P2 — Event Sources & Monitors (owner notes)

## What is in `events/`

| File | Role |
| --- | --- |
| `events.h` | Contract v1, signatures unchanged: `load_scenario`, `inject`, `flight_monitor`, `queue_monitor` |
| `injector.c` | Scenario parser (whole file validated before replay) and real-time replay |
| `monitors.c` | Sensor table, T1 / T2 detection rules, detection-delay records |
| `events_internal.h` | Internal interface shared by the two files above and the P2 tools |
| `scenarios/*.txt` | `normal`, `overload`, `gate_failure`, `rush_hour`, `random` |
| `gen_scenario.py` | Random aperiodic scenario generator (Poisson arrivals, fixed seed) |
| `events_test.c` | Standalone tests (parser, rate, thresholds, watchdog, full replay) |
| `events_bench.c` | Event rate vs detection delay benchmark |

`core/Makefile` still compiles only `injector.c` and `monitors.c`: no change to `core/` or `common/`.

## How an event flows

```
scenario line ──replay at t_ms / RATE_MULTIPLIER──┐
                                                  │
  DELAY, QUEUE_SPIKE  (sensor readings) ──► sensor table ──► T1 / T2 job detects
                                                               threshold ──► inject()
  GATE_FAILURE, AI_RESULT, DECISION (pushed alarms) ─────────────────────► inject()

inject() = log_event(NODE_FLIGHTS_A) + send_msg(NODE_DECISION_C)
```

* The replay sleeps with `clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME)` to
  absolute release times computed from the start, so lateness never accumulates.
* Every sensor reading is also logged with `stage=sensor`, every detected event
  with `stage=detected` and the measured `detect_delay_us`, every alarm with
  `stage=direct`. `value=` stays the first key of the payload, as before.
* `message_t.timestamp_us` is the time the message is sent, so P5 can compute
  network latency from it.
* `inject()` always sends the event, even if logging fails, and returns the
  first error.

### Detection rules (T1, T2)

| Monitor | T = D | Raises | Rule |
| --- | --- | --- | --- |
| T1 `flight_monitor` | 100 ms | `EV_FLIGHT_DELAY` | delay ≥ `DELAY_THRESHOLD_MIN` (default 10 min) and different from the last value reported for that flight. 20 → 25 is raised again, 20 → 20 is not; going under the threshold re-arms. |
| T2 `queue_monitor` | 500 ms | `EV_QUEUE_SPIKE` | rising edge of queue ≥ `QUEUE_THRESHOLD` (default 100 people); re-arms under 80 % of it (hysteresis); raises again when the queue grew by 25 people since the last alert. |

The thresholds can be changed with environment variables of the same names.
An idle job only takes a mutex and scans 16 slots: no I/O, no allocation.
Logging and sending happen after the mutex is released.

**Watchdog.** While the injector waits between two lines, it checks every 50 ms
for readings that no monitor has picked up for 3 periods (300 ms for T1, 1.5 s
for T2) and detects them itself (`detected_by=watchdog`). In the integrated run
this count is 0; it only matters when the monitors are not running (unit tests)
or are starved. Before `load_scenario` returns, it waits for the monitors to
see the last readings, so `main.c` never sends its stop message ahead of them.

### Overload parameter

One parameter: **`RATE_MULTIPLIER`**. The file directive `RATE_MULTIPLIER=N`
divides every offset by N (`overload.txt` uses 2). The environment variable of
the same name overrides the directive, without editing any file:

```sh
RATE_MULTIPLIER=4 make -C core run              # normal.txt 4x faster
RATE_MULTIPLIER=8 make -C core run-overload     # overload at 8x instead of 2x
```

Decimal values are accepted (`1.5`); the range is (0, 1000].

## Scenario format

`t_ms;type;flight;value`, one event per line, `#` comments, blank lines and
spaces around fields allowed, CRLF accepted. Times must not go backwards.
Values are checked per type:

| Type | Value |
| --- | --- |
| `DELAY` | minutes, integer 0..1440 |
| `QUEUE_SPIKE` | people, integer 0..100000 |
| `GATE_FAILURE` | gate name `G` + 1-3 digits (G12, G15, G18) |
| `AI_RESULT` | risk in [0, 1] |
| `DECISION` | short text |

Flight: 1-7 letters/digits (fits `message_t.flight[8]`). A wrong line stops
the load **before anything is sent**, with the file name and line number:
`[P2] scenario rejected: events/scenarios/x.txt:3: bad value '-3' for DELAY`.

| Scenario | Content |
| --- | --- |
| `normal.txt` | TU701 reference (unchanged): delay 20, G12 failure, queue 120, risk 0.87 over 180 s |
| `overload.txt` | Same with demo values (delay 25, queue 150), `RATE_MULTIPLIER=2` → 90 s |
| `gate_failure.txt` | TU701 delayed, then G12, G15, G18 fail every 3 s |
| `rush_hour.txt` | TU701/TU702/TU703 and a growing queue over 28 s; covers every threshold case |
| `random.txt` | 33 aperiodic events over 60 s, seed 42 (`make -C events random` regenerates it) |

## Build, test, measure (Linux, from the repository root)

```sh
make -C core                 # integrated build, still warning-free
make -C events run-test      # 94 checks, about 6 s
make -C events run-bench     # rush_hour at x1 x2 x4 x8 x16, about 1 min
```

Output in `results/` (CSV files are git-ignored, see `results/README.md`):
`event_detection_<scenario>.csv` (one row per detection),
`event_summary.csv` (one row per replay), `event_rate_bench.csv`.

## Measured results (Linux VM, default scheduler, 7 Dec 2026)

`rush_hour.txt` with T1 and T2 in their own periodic threads (`events_bench`):

| Rate | Event rate (ev/s) | Injector lateness max | T1 detection mean / max | T2 detection mean / max | T2 readings merged | Queue alerts sent |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| x1 | 0.54 | 0.11 ms | 99.5 / 99.6 ms | 499.6 / 499.8 ms | 0 | 4 |
| x2 | 1.07 | 4.53 ms | 99.1 / 99.1 ms | 498.6 / 499.4 ms | 0 | 4 |
| x4 | 2.14 | 0.17 ms | 98.7 / 98.8 ms | 498.8 / 499.0 ms | 0 | 4 |
| x8 | 4.29 | 0.17 ms | 58.1 / 98.2 ms | 462.4 / 498.3 ms | 1 | 3 |
| x16 | 7.48 | 0.43 ms | 57.3 / 72.5 ms | 422.5 / 497.6 ms | 3 | 2 |

What this shows:

* **Detection delay ≤ T of the monitor** (plus its response time). At x1–x4 the
  scenario offsets are multiples of the periods, so readings land just after a
  job and wait almost a full period: this is the worst case. With unaligned
  arrivals (x8, x16, `random.txt`) the mean drops toward T/2.
* **Polling loses information when readings arrive faster than T.** From x8
  on, queue readings are 250 ms apart or less, which is below T2 = 500 ms: some
  readings are overwritten before T2 sees them, and fewer queue alerts go out
  (4 → 2). A monitor period must be shorter than the minimum time between two
  readings it must not miss. Pushed alarms (`GATE_FAILURE`) are not affected.
* The injector itself stays accurate (lateness under 1 ms except one 4.5 ms outlier).

In the integrated run (`smart_airport`, normal.txt at x30), T1 jobs took
4.9 µs on average (173 µs max) and T2 jobs 12.7 µs (152 µs max): far below the
7 ms and 25 ms estimates in the task table.

## Reply to P6 (contracts v1) — draft

> **OK for v1**, with one clarification and one additive point. No signature
> changed, nothing changed in `common/` or `core/`, `make -C core` builds
> without warnings and `make -C core run` runs end to end.
>
> 1. **Clarification on `load_scenario`.** `DELAY` and `QUEUE_SPIKE` lines are
>    sensor readings: T1 and T2 detect them and send the event when a threshold
>    is crossed (delay ≥ 10 min, queue ≥ 100 with hysteresis). So the decision
>    node receives them up to 100 ms (T1) / 500 ms (T2) after the scenario time,
>    and a delay under the threshold (TU702, 5 min) does not reach it.
>    `GATE_FAILURE`, `AI_RESULT` and `DECISION` are still sent immediately.
>    The thresholds can be changed with `DELAY_THRESHOLD_MIN` / `QUEUE_THRESHOLD`.
>    Can you write this in CONTRACTS.md?
> 2. **Additive (v1.1?):** the environment variable `RATE_MULTIPLIER` overrides
>    the file directive, so the prof can stress with one parameter:
>    `RATE_MULTIPLIER=8 make -C core run-overload`. Decimals accepted.
> 3. Small behaviour notes: `timestamp_us` is now the send time (was the
>    scheduled time) so P5's latency is right; payloads keep `value=` first and
>    add `stage=sensor|detected|direct`; `inject()` sends even if logging fails.
>
> Two things I found in `core/` while testing (your call):
>
> * Under overload, `trigger_sporadic` correctly rejects T3_AI with `-EAGAIN`
>   when two delays arrive less than 200 ms apart, but `decision_node_worker`
>   then marks the run as failed and the program exits with 1. This happens as
>   soon as the rate goes up, and also when T1 detects two flights in the same
>   job. Reproduce: `RATE_MULTIPLIER=20 RT_SCENARIO_FILE=events/scenarios/rush_hour.txt ./core/build/smart_airport`.
>   Could the rejection be counted as a measured result instead of a failure?
>   Otherwise `make run-overload` fails right when the prof stresses it.
> * `decision.c` sends the TU701 features to the AI and prints a TU701 final
>   decision even when the event is for TU703. Fine for the reference
>   scenario, but `rush_hour.txt` only shows TU701 decisions.
> * Measured: T1 ≈ 5 µs and T2 ≈ 13 µs per job (task table says 7 ms / 25 ms),
>   if P4 wants real C values. Also, `log_event` opens and closes
>   `results/events.csv` on every call; on the shared Windows folder this cost
>   tens of ms per call in the day-one stubs.
