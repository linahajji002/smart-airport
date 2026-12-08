# AI Smart Airport

Day-one skeleton for the INSAT real-time systems project on smart connection management. The AI estimates missed-connection risk; real-time scheduling is responsible for meeting task deadlines.

See [common/CONTRACTS.md](common/CONTRACTS.md) for frozen interfaces, timing units, protocol, assumptions, and module ownership.

## Build and run (Linux)

From the repository root, run `make -C core` and then `./core/build/smart_airport`. The run writes `results/task_metrics.csv` and `results/events.csv`. `make -C core race-demo SYNC=0` builds the intentionally unsynchronized race example; `make -C core race-demo SYNC=1` builds the mutex-protected version. The scheduler sample is `./core/build/sched_sim`. Run the dummy AI server with `python3 ai/ai_server.py` from the repository root.

`events/scenarios/normal.txt` is the reference TU701 timeline. `events/scenarios/overload.txt` uses its single `RATE_MULTIPLIER=2` directive to double event rate. Scenario playback is relative to the stated 10:05 start and runs at real-time scale.

 wsl.exe -d Ubuntu-24.04 -- bash -lc "cd /mnt/c/Projects/smart-airport && make -C core && make -C network test"
 wsl.exe -d Ubuntu-24.04 -- bash -lc "cd /mnt/c/Projects/smart-airport && python3 network/demo/demo_server.py"                                


