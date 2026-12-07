# AI Smart Airport Contracts

## Changelog

- 1.1: added `task_t.risk` for AI priority mode (P4).

## Ownership

P1 owns `ai/`; P2 owns `events/`; P3 owns `resources/`; P4 owns `scheduler/`; P5 owns `network/`; P6 alone owns `common/` and `core/`. Everyone may contribute to `results/README.md`. The interfaces in `common/common.h` and this file are contract v1.1; changes require coordination through P6.

Team: P1=@[ ] P2=@[ ] P3=@[ ] P4=@[ ] P5=@[ ] P6=@[ ]. Repository: [ ]. Run mode: [one machine / several PCs]. OS: [ ].

## Shared C Contract

`message_t` timestamps are monotonic microseconds. `task_t.C_us`, `T_us`, and `D_us` are microseconds; task owners set task metadata, and the scheduler fills `task_t.priority`. `task_t.risk` is the AI risk in [0,1] and defaults to 0. Node identifiers are `NODE_FLIGHTS_A`, `NODE_AI_B`, and `NODE_DECISION_C`; `NODE_PASSENGERS` is optional. Event types are the five values in `common.h`. Strings are fixed-size, NUL-terminated buffers; senders must not overrun them.

## Module API Rules

All C APIs return `0` on success and a negative errno-style value on failure, except a documented count/identifier result. Callback type is `void (*)(void)`. Period and deadline arguments are positive `int` microseconds. `start_periodic(fn, T_us, D_us)` creates a monotonic absolute-time periodic thread. `start_sporadic(fn, D_us)` creates a condition-variable-driven thread; `trigger_sporadic(fn)` rejects an already-pending or too-early trigger with `-EAGAIN`, logs the rejection, and uses `D_us` as its minimum inter-arrival time. Callback function pointers are unique task identities. `rt_shutdown()` asks all registered real-time threads to stop and joins them. Scheduler priorities use lower numeric values for higher priority; the scheduler fills `task_t.priority`.

`reserve_gate(flight, gate_out, gate_size)` writes the selected gate into the caller's buffer. Gates are selected in G12, G15, G18 order when free. `acquire_bus()` waits for one of five bus permits. `send_msg(node, msg)` queues for the receiving node; `recv_msg(node, out)` waits for its next message. The day-one transport is an in-process stub; P5 replaces its implementation with TCP while preserving this API and timestamp field.

`load_scenario(file)` reads `t_ms;type;flight;value` lines in ascending relative-time order and injects them at their scheduled offsets. Supported event type strings are `DELAY`, `GATE_FAILURE`, `QUEUE_SPIKE`, `AI_RESULT`, and `DECISION`. `RATE_MULTIPLIER=N` is the sole scenario control directive and divides event offsets by N. `inject(event)` logs and queues one event.

## AI TCP Protocol

P1's server listens on `PORT_AI=5050` by default, matching the Makefile and C client. Requests and responses are one JSON object per line, UTF-8 encoded. A request is `{"id":42,"flight":"TU701","delay":20,"connections":35,"time_left":35,"gate_distance":600,"security_wait":18}`. Input order is delay minutes, connection-person count, time-left minutes, gate distance metres, and security-wait minutes. A response is `{"id":42,"flight":"TU701","risk":0.87,"inference_ms":2.4,"ts":123456789}`; `ts` is the server's monotonic timestamp in microseconds. `inference_ms` is measured using `time.perf_counter()` around inference only. Risk is in [0,1]. Risk above 0.8 is urgent; AI priority is a function of risk and deadline, and may never authorize violating a hard deadline. The day-one dummy returns fixed risk 0.87 until the model is supplied.

### Risk-to-priority rule

For AI scheduling, critical tasks run before non-critical tasks; critical tasks use their real EDF deadlines. Non-critical tasks use `virtual_deadline = release + D * (1 - 0.5 * risk)`, clamped to at least `release + C`. Risk above 0.8 is urgent. Deadline misses are always judged against the real deadline, never the virtual deadline.

## Timing, Metrics, and Scheduling

Periodic jobs use `clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME)` and advance release times by the period to avoid drift. Sporadic threads block on a condition variable. Task periods and deadlines are microseconds in C; the table uses milliseconds for readability.

| Name | Role | C (ms) | T / min inter-arrival (ms) | D (ms) | Type | Criticality |
| --- | --- | ---: | ---: | ---: | --- | --- |
| T1_flight | Flight monitor | 7 (estimate) | 100 | 100 | Periodic | Critical |
| T2_queue | Queue monitor | 25 (estimate) | 500 | 500 | Periodic | Non-critical |
| T3_AI | AI prediction | 5 (estimate) | 200 | 200 | Sporadic | Non-critical |
| T4_decision | Decision / resources | 5 (estimate) | 100 | 100 | Sporadic | Critical |
| critical_alert | Gate-failure alert | 1 (estimate) | 50 | 50 | Sporadic | Critical |
| historical_AI | Historical AI analysis | 40 (estimate) | 1000 | 5000 | Periodic | Non-critical |
| find_gate | Gate allocation job | 5 (estimate) | 20 | 20 | Sporadic | Critical |
| compute_path | Passenger path job | 10 (estimate) | 50 | 50 | Sporadic | Non-critical |
| notify | Passenger notification | 1 (estimate) | — | — | Aperiodic | Non-critical |

The six POSIX task threads are T1 through historical_AI. The decision scheduler receives find_gate, compute_path, and notify jobs; notify executes as a joined one-shot thread with no hard deadline. C values are initial estimates; `exec_us` in the metrics CSV is measured per job. The scheduler API accepts RM, DM, EDF, and AI policies. The study base set for decision jobs is (period, execution) = (20,5), (50,10), (100,20) ms.

## Scenario and Resource Reference

TU701 is planned for 10:20 at G12 with 240 passengers, including 35 connections, and next flight 11:15. Reference events are delay +20 minutes at 10:05, G12 failure at 10:06, queue 120 at 10:07, and AI risk 0.87 at 10:08. Near-simultaneous gate requests resolve TU701 to G15 and TU702 to G18. The final demo changes delay to 25 and queue to 150. Five bus permits are shared. The risk priority example is TU701 0.87, TU703 0.65, TU702 0.20.

## Assumptions

- The run target is Linux with POSIX threads, semaphores, and sockets; the current authoring workspace may be Windows. The default pthread scheduler is used; SCHED_FIFO is not enabled.
- Scenario time is relative to the first event. The normal scenario takes 180 seconds at real-time scale; P2's `RATE_MULTIPLIER=2` overload directive halves its offsets to 90 seconds.
- G12 is unavailable at startup in the day-one resources stub, so the demonstrated TU701/TU702 allocations are G15/G18.
- Historical AI analysis uses T=1000 ms and D=5000 ms because the statement does not specify values.
- C values in the task table are estimates pending measurements; per-job execution time is recorded as `exec_us`. Decision subtask timings use the project study base set.
- A sporadic task's minimum inter-arrival time equals its D value. Triggers received while a job is pending or before that interval expires are rejected with `-EAGAIN` and logged; they are not queued or delayed.
- The AI port is 5050 (`PORT_AI` in the Makefile and C client). If the server cannot be reached or returns an invalid response, P6 logs a warning and uses risk 0.87 with `source=fallback`; valid server replies use `source=server`.
- Each run resets its selected task-metrics CSV; timeline rows append with the `timestamp_us,step,flight,detail` schema. Normal and overload runs use separate files.
- The day-one P5 transport remains in-process.