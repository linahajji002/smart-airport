# Results

`task_metrics.csv` contains per-job timing and deadline results for the normal run.
`task_metrics_overload.csv` contains per-job timing and deadline results for the overload run.
`timeline.csv` contains the normal run's monotonic end-to-end timeline.
`timeline_overload.csv` contains the overload run's monotonic end-to-end timeline.
`events.csv` contains timestamped event and decision log records.
`resource_race.csv` (P3) has one row per gate claim from race_demo.c: SYNC=0 shows both flights claiming G15, SYNC=1 shows G15/G18.
`resource_race_summary.csv` (P3) has one row per race-demo run: gate claim counts, measured mutex wait, and verdict.
`resource_lock_wait.csv` (P3) is the contention benchmark: mean/max gate-mutex and bus-semaphore wait times under 8 threads. Generate it with `make -C resources run-bench` on the Linux target.
`event_detection_<scenario>.csv` (P2) has one row per sensor reading processed by T1/T2: value, detection delay, action (raised, below_threshold, suppressed) and who detected it.
`event_summary.csv` (P2) has one row per scenario replay: event rate, injector lateness, detection delay mean/max per monitor, merged readings.
`event_rate_bench.csv` (P2) is the event-rate benchmark: rush_hour.txt at x1..x16 with real T1/T2 threads. Generate it with `make -C events run-bench`.
