"""EastOS 内存管理性能测试：复用现有换页负载，输出新指标。"""
import argparse
from pathlib import Path
import re
from statistics import median

from qemu_session import run_command

BANDS = (0, 25, 50, 75)
SAMPLES_PER_BAND = 256
MICROSECONDS_PER_TICK = 0.1  # QEMU virt 10 MHz
CASES = ('alloc', 'mixed', 'sequential')
TITLE = {'alloc': '物理页分配与释放', 'mixed': '混合访问负载', 'sequential': '顺序访问负载'}
ALLOC = re.compile(
    r'\[membench-alloc\] pressure=(\d+) op=(clock|alloc|free) n=(\d+) '
    r'min=(\d+) max=(\d+) total=(\d+)')
WATER = re.compile(r'\[membench-watermark\] pressure=(\d+) held=(\d+) free=(\d+)')
ALLOC_PASS = re.compile(r'\[membench\] PASS mode=allocator baseline=(\d+) after=(\d+)')
FAULT = re.compile(
    r'\[membench-fault\] class=(no_swap|with_swap) n=(\d+) min=(\d+) '
    r'max=(\d+) total=(\d+)')
RESIDENT = re.compile(r'\[membench-resident\] peak_pages=(\d+) pid=(\d+) limit=(\d+)')
FAULT_PASS = re.compile(r'\[membench\] PASS mode=faults result=(-?\d+) faults=(\d+) failed=(\d+)')


def latency(values):
    n, low, high, total = map(int, values)
    if (n == 0 and (low or high or total)) or not n * low <= total <= n * high:
        raise ValueError('延迟计数、最小值、最大值和总量不一致。')
    return n, low, high, total


def parse_allocator(text):
    end = ALLOC_PASS.findall(text)
    if len(end) != 1 or '[membench] FAIL' in text:
        raise ValueError('物理页基准未通过，或缺少空闲页回收检查。')
    before, after = map(int, end[0])
    if before < 128 or after != before:
        raise ValueError('可用页不足，或结束时空闲页数未恢复。')
    marks = [tuple(map(int, m)) for m in WATER.findall(text)]
    if [m[0] for m in marks] != list(BANDS):
        raise ValueError('压力水位不完整或顺序错误。')
    for pressure, held, free in marks:
        if held != before * pressure // 100 or free + held != before:
            raise ValueError(f'{pressure}% 水位实际空闲计数与预期不符。')
    raw = ALLOC.findall(text)
    data = {(int(p), op): latency(rest) for p, op, *rest in raw}
    keys = {(0, 'clock')} | {(p, op) for p in BANDS for op in ('alloc', 'free')}
    if len(raw) != len(keys) or data.keys() != keys or any(v[0] != SAMPLES_PER_BAND for v in data.values()):
        raise ValueError('分配、释放或时钟对照样本数量不完整。')
    return data


def parse_faults(text):
    end = FAULT_PASS.findall(text)
    resident = RESIDENT.findall(text)
    if len(end) != 1 or len(resident) != 1 or '[membench] FAIL' in text:
        raise ValueError('缺页负载未通过，或缺少驻留集报告。')
    result, faults, failed = map(int, end[0])
    pages, pid, limit = map(int, resident[0])
    raw = FAULT.findall(text)
    data = {kind: latency(rest) for kind, *rest in raw}
    if (result != 37 or failed or len(raw) != 2 or data.keys() != {'no_swap', 'with_swap'}
            or not data['with_swap'][0] or sum(s[0] for s in data.values()) != faults
            or not 0 < pages <= limit or pid < 1):
        raise ValueError('缺页分类、用例退出值或驻留上限不一致。')
    return data, pages, pid, limit


def describe(rows):
    valid = [r for r in rows if r[0]]
    if not valid:
        return '未触发（0 样本）'
    n = sum(r[0] for r in valid)
    low = min(r[1] for r in valid)
    high = max(r[2] for r in valid)
    avg = sum(r[3] for r in valid) / n
    return (f'{low * MICROSECONDS_PER_TICK:.2f} / '
            f'{avg * MICROSECONDS_PER_TICK:.2f} / '
            f'{high * MICROSECONDS_PER_TICK:.2f} μs（{n} 次）')


def summarize(series):
    print('\n延迟统计：最小 / 加权平均 / 最大')
    if series.get('alloc'):
        runs = series['alloc']
        print(f'时钟读数对照（未扣除）：{describe([r[(0, "clock")] for r in runs])}')
        for p in BANDS:
            alloc = describe([r[(p, 'alloc')] for r in runs])
            release = describe([r[(p, 'free')] for r in runs])
            print(f'占用初始空闲页 {p}%：分配 {alloc}；释放 {release}')
    for case in ('mixed', 'sequential'):
        if not series.get(case):
            continue
        records = series[case]
        memory_only = describe([r[0]['no_swap'] for r in records])
        backing_io = describe([r[0]['with_swap'] for r in records])
        peak = max(records, key=lambda r: r[1])
        typical = median(r[1] for r in records)
        print(f'{TITLE[case]}：无交换 I/O {memory_only}；有交换 I/O {backing_io}')
        print(f'  单进程可换页数据峰值 {peak[1]} 页（{peak[1] * 4} KiB，PID {peak[2]}），'
              f'各轮峰值中位数 {typical:g} 页，上限 {peak[3]} 页')


def main():
    parser = argparse.ArgumentParser(description='EastOS 内存管理微基准')
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    parser.add_argument('--kernel', type=Path, default=Path('build/kernel.elf'))
    parser.add_argument('--repeat', type=int, default=5)
    parser.add_argument('--case', choices=CASES, help='仅运行指定用例')
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error('--repeat 必须大于 0。')
    kernel = args.kernel.resolve()
    if not kernel.is_file() or not kernel.with_name('boot.tar').is_file():
        parser.error('找不到 kernel.elf 或 boot.tar，请先运行 make。')
    cases = (args.case,) if args.case else CASES
    series = {case: [] for case in cases}
    print('内存管理微基准：单核 QEMU virt，128 MiB，10 MHz 来宾时钟。', flush=True)
    try:
        for trial in range(1, args.repeat + 1):
            order = cases if trial % 2 else tuple(reversed(cases))
            for position, case in enumerate(order, 1):
                number = (trial - 1) * len(cases) + position
                print(f'[进行中] {number}/{args.repeat * len(cases)} {TITLE[case]}', flush=True)
                parse = parse_allocator if case == 'alloc' else parse_faults
                series[case].append(run_command(args.qemu, kernel, f'membench {case}',
                                                parse, timeout=60))
                print(f'[通过] 第 {trial} 轮：{TITLE[case]}', flush=True)
    except (OSError, RuntimeError) as exc:
        print(f'[失败] {exc}', flush=True)
        return 1
    summarize(series)
    print('仅当前版本的测量，不是与 main 的对照。')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
