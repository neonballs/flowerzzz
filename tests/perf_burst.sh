#!/bin/bash
# perf guard for the task runtime. Not part of run_tests.sh (it times things,
# and a loaded machine should not fail the suite) - run it by hand after
# touching fz_pool_submit / fz_worker.
#
# 50,000 horseback tasks, native, best of 5.  7.5.0 (one lock + one futex wake
# per task): ~60 ms.  7.5.1 (batched submit, batched pop): ~10 ms.
# Fail above 30 ms - that is still 3x headroom, but it catches a return to
# per-task locking.
cd "$(dirname "$0")/.." || exit 1
out=$(mktemp -d)
python3 flowerzzz.py --no-warn tests/t_task_burst.fz --opt 3 --native -o "$out/burst" >/dev/null 2>&1 || {
  echo "perf_burst: build failed"; rm -rf "$out"; exit 1; }
best=999999
for i in 1 2 3 4 5; do
  t0=$(date +%s%N); "$out/burst" >/dev/null; t1=$(date +%s%N)
  ms=$(( (t1 - t0) / 1000000 ))
  [ "$ms" -lt "$best" ] && best=$ms
done
rm -rf "$out"
if [ "$best" -gt 30 ]; then
  echo "perf_burst: FAIL ${best} ms (budget 30 ms for 50k tasks)"; exit 1
fi
echo "perf_burst: ok ${best} ms for 50k tasks (budget 30 ms)"
