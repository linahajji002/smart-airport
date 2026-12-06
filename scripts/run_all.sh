#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
make -C "$ROOT/core" run
cd "$ROOT"
./core/build/sched_sim
./core/build/race_demo