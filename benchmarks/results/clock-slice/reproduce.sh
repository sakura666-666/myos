#!/usr/bin/env bash
# 从包含实验数据的 Git 工作树运行。保留临时工作树、日志及逐轮数据。
set -euo pipefail
repo=$(git rev-parse --show-toplevel)
fixtures="$repo/user/tests/results/clock-slice"
run=$(mktemp -d "${TMPDIR:-/tmp}/eastos-clock-slice.XXXXXX")
echo "实验目录 $run"
cd "$run"
for variant in base probe sched stress; do
    git -C "$repo" worktree add --detach "$run/$variant" 4267725
done
git -C "$repo" worktree add --detach "$run/try1" 882b549
git -C probe apply "$fixtures/clean-clock.patch"
git -C sched apply "$fixtures/adaptive-slice.patch"
git -C stress apply "$fixtures/dirty-cold-guest.patch"
for variant in try1 base probe sched; do
    make -C "$variant" test TEST_REPEAT=2 >"$variant.test.log" 2>&1
done
for variant in probe sched; do cp base/build/boot.tar "$variant/build/boot.tar"; done
host=base/user/tests/host
for round in 1 2 3 4 5 6; do
    order=(base probe)
    if (( round % 2 == 0 )); then order=(probe base); fi
    for variant in "${order[@]}"; do
        python3 "$host/mem_strategies.py" --kernel "$variant/build/kernel.elf" \
            --repeat 1 --csv "$variant.$round.csv"
    done
done
python3 "$host/wakeup.py" --rr base/build/kernel.elf --candidate sched/build/kernel.elf \
    --rounds 6 --csv sched-wake.csv
for variant in try1 base probe sched; do make -C "$variant" build-compare-all; done
for area in memory process; do
    candidate=probe
    if [[ $area == process ]]; then candidate=sched; fi
    python3 "$host/compare_all.py" --area "$area" --repeat 6 \
        --target try1=try1/build-compare/kernel.elf --target prev=base/build-compare/kernel.elf \
        --target "opt=$candidate/build-compare/kernel.elf" --csv "$area.csv"
done
make -C stress
for variant in base probe; do
    mkdir -p "stress-pair/$variant"
    cp "$variant/build/kernel.elf" stress/build/boot.tar "stress-pair/$variant/"
done
python3 "$fixtures/stress-run.py"

