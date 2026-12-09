"""EastOS 内存正确性与边界回归（由 make test 调用）。"""
import argparse
from pathlib import Path
import re

from qemu_session import run_command

FULL = '[memreg] PASS case=full pages=96 passes=2'
DIRTY = '[memreg] PASS case=dirty cycles=2'
RECLAIM = '[memreclaim] PASS runs=4'
RECLAIM_ROW = re.compile(
    r'\[memreclaim-run\] iteration=(\d+) result=(-?\d+) '
    r'free_before=(\d+) free_after=(\d+) slots_before=(\d+) slots_after=(\d+) faults=(\d+)')


def check_guest(text, marker):
    lines = [line.strip() for line in text.splitlines()]
    if (lines.count(marker) != 1 or lines.count('[memobserve] result=37') != 1
            or any('[memreg] FAIL' in line for line in lines)):
        raise ValueError('未收到唯一的校验通过标记与退出值 37，或发现校验失败。')
    return ('来宾逐字校验通过；退出值 37。',)


def check_read_paging(text, empty):
    if text.splitlines().count('[run] result=37' if empty else '[memobserve] result=37') != 1:
        raise ValueError(text)
    if empty:
        paging = re.search(r'\[paging\] faults=(\d+) page_ins=(\d+) dirty_outs=(\d+) swap_requests=(\d+)', text)
        if not paging or any(map(int, paging.groups())):
            raise ValueError(text)
    return ('EOF 零换页' if empty else '短读后驱逐、重读内容正确',)


def check_reclaim(text):
    lines = [line.strip() for line in text.splitlines()]
    if (lines.count(RECLAIM) != 1
            or any('[memreclaim] FAIL' in line or '[memreg] FAIL' in line for line in lines)):
        raise ValueError('未收到完整的退出回收通过标记，或发现失败。')
    rows = [tuple(map(int, match.groups())) for line in lines
            if (match := RECLAIM_ROW.fullmatch(line))]
    if [row[0] for row in rows] != [1, 2, 3, 4]:
        raise ValueError('必须收到同一次 QEMU 启动中的 4 条有序回收记录。')
    baseline_free, baseline_slots = rows[0][2], rows[0][4]
    report = []
    for iteration, result, before, after, slots_before, slots_after, faults in rows:
        if (result != 37 or faults <= 0 or before <= 0 or before != after
                or before != baseline_free or slots_before != slots_after
                or slots_before != baseline_slots):
            raise ValueError(f'第 {iteration} 次退出后的空闲页、交换区占用或退出值不符合预期。')
        report.append(f'第 {iteration} 次：空闲页 {before} → {after}；交换区占用进程槽 '
                      f'{slots_before} → {slots_after}；数据缺页 {faults} 次。')
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    parser.add_argument('--kernel', type=Path, default=Path('build/kernel.elf'))
    args = parser.parse_args()
    kernel = args.kernel.resolve()
    if not kernel.is_file() or not kernel.with_name('boot.tar').is_file():
        parser.error('找不到 kernel.elf 或 boot.tar，请先运行 make。')
    cases = (
        ('空读', 'run eofprobe.elf', lambda text: check_read_paging(text, True)),
        ('短读写脏与驱逐', 'memobserve readback.elf', lambda text: check_read_paging(text, False)),
        ('整页内容', 'memobserve memory-full.elf', lambda text: check_guest(text, FULL)),
        ('脏页二次改写', 'memobserve memory-dirty.elf', lambda text: check_guest(text, DIRTY)),
        ('进程退出回收', 'memreclaim', check_reclaim),
    )
    failed = False
    for index, (description, command, check) in enumerate(cases, 1):
        print(f'[进行中] {index}/{len(cases)} 内存回归：{description}', flush=True)
        try:
            report = run_command(args.qemu, kernel, command, check, timeout=90)
        except (OSError, RuntimeError) as exc:
            failed = True
            print(f'[失败] {description}：{exc}', flush=True)
            continue
        for row in report:
            print(f'  {row}', flush=True)
        print(f'[通过] {description}', flush=True)
    return int(failed)


if __name__ == '__main__':
    raise SystemExit(main())
