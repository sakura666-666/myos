"""EastOS 内存管理性能测试：复用现有换页负载，输出新指标。"""
import argparse
import csv
from datetime import datetime, timezone
from pathlib import Path
import re
from statistics import median
from typing import NamedTuple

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


class AllocatorReport(NamedTuple):
    latency: dict
    watermarks: list
    baseline: int
    after: int


class FaultReport(NamedTuple):
    latency: dict
    peak_pages: int
    peak_pid: int
    resident_limit: int
    exit_status: int
    faults: int
    failed: int


CSV_FIELDS = (
    'round', 'workload', 'progress', 'metric', 'pressure_percent', 'held_pages', 'free_pages',
    'baseline_free_pages', 'after_free_pages', 'samples', 'min_ticks', 'max_ticks', 'total_ticks',
    'min_us', 'mean_us', 'max_us', 'faults', 'failed_faults', 'exit_status',
    'peak_pages', 'peak_kib', 'peak_pid', 'resident_limit_pages',
)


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
    return AllocatorReport(data, marks, before, after)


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
    return FaultReport(data, pages, pid, limit, result, faults, failed)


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


def csv_latency(sample):
    n, low, high, total = sample
    return dict(samples=n, min_ticks=low, max_ticks=high, total_ticks=total,
                min_us=f'{low * MICROSECONDS_PER_TICK:.2f}' if n else '',
                mean_us=f'{total / n * MICROSECONDS_PER_TICK:.2f}' if n else '',
                max_us=f'{high * MICROSECONDS_PER_TICK:.2f}' if n else '')


def round_rows(trial, case, position, report):
    common = dict(round=trial, workload=case, progress=position)
    if case == 'alloc':
        common.update(baseline_free_pages=report.baseline, after_free_pages=report.after)
        yield dict(common, metric='clock', **csv_latency(report.latency[(0, 'clock')]))
        for pressure, held, free in report.watermarks:
            for op in ('alloc', 'free'):
                yield dict(common, metric=op, pressure_percent=pressure,
                           held_pages=held, free_pages=free,
                           **csv_latency(report.latency[(pressure, op)]))
    else:
        common.update(faults=report.faults, failed_faults=report.failed,
                      exit_status=report.exit_status, peak_pages=report.peak_pages,
                      peak_kib=report.peak_pages * 4, peak_pid=report.peak_pid,
                      resident_limit_pages=report.resident_limit)
        for kind in ('no_swap', 'with_swap'):
            yield dict(common, metric=kind, **csv_latency(report.latency[kind]))


def show_round(trial, case, report):
    print(f'\n第 {trial} 轮 · {TITLE[case]}（最小 / 平均 / 最大）')
    if case == 'alloc':
        print(f'  初始空闲 {report.baseline} 页，结束空闲 {report.after} 页')
        print(f'  时钟读数对照：{describe([report.latency[(0, "clock")]])}')
        for pressure, held, free in report.watermarks:
            print(f'  压力 {pressure}%：持有 {held} 页，采样前空闲 {free} 页')
            print(f'    分配：{describe([report.latency[(pressure, "alloc")]])}')
            print(f'    释放：{describe([report.latency[(pressure, "free")]])}')
    else:
        print(f'  缺页 {report.faults} 次，失败 {report.failed} 次，退出值 {report.exit_status}')
        print(f'  无交换 I/O：{describe([report.latency["no_swap"]])}')
        print(f'  有交换 I/O：{describe([report.latency["with_swap"]])}')
        print(f'  驻留峰值：PID {report.peak_pid}，{report.peak_pages} / '
              f'{report.resident_limit} 页（峰值 {report.peak_pages * 4} KiB）')
    print(flush=True)


def summarize(series):
    print('\n延迟统计：最小 / 加权平均 / 最大')
    if series.get('alloc'):
        runs = series['alloc']
        print(f'时钟读数对照（未扣除）：{describe([r.latency[(0, "clock")] for r in runs])}')
        for p in BANDS:
            alloc = describe([r.latency[(p, 'alloc')] for r in runs])
            release = describe([r.latency[(p, 'free')] for r in runs])
            print(f'占用初始空闲页 {p}%：分配 {alloc}；释放 {release}')
    for case in ('mixed', 'sequential'):
        if not series.get(case):
            continue
        records = series[case]
        memory_only = describe([r.latency['no_swap'] for r in records])
        backing_io = describe([r.latency['with_swap'] for r in records])
        peak = max(records, key=lambda r: r.peak_pages)
        typical = median(r.peak_pages for r in records)
        print(f'{TITLE[case]}：无交换 I/O {memory_only}；有交换 I/O {backing_io}')
        print(f'  单进程可换页数据峰值 {peak.peak_pages} 页（{peak.peak_pages * 4} KiB，PID {peak.peak_pid}），'
              f'各轮峰值中位数 {typical:g} 页，上限 {peak.resident_limit} 页')


def main():
    parser = argparse.ArgumentParser(description='EastOS 内存管理微基准')
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    parser.add_argument('--kernel', type=Path, default=Path('build/kernel.elf'))
    parser.add_argument('--repeat', type=int, default=5)
    parser.add_argument('--case', choices=CASES, help='仅运行指定用例')
    parser.add_argument('--csv', type=Path, help='另指定 CSV 输出路径；不覆盖已有文件')
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error('--repeat 必须大于 0。')
    kernel = args.kernel.resolve()
    if not kernel.is_file() or not kernel.with_name('boot.tar').is_file():
        parser.error('找不到 kernel.elf 或 boot.tar，请先运行 make。')
    cases = (args.case,) if args.case else CASES
    series = {case: [] for case in cases}
    stamp = datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
    path = args.csv or kernel.parent / f'mem-bench-{stamp}.csv'
    print('内存管理微基准：单核 QEMU virt，128 MiB，10 MHz 来宾时钟。', flush=True)
    saved = False
    try:
        with path.open('x', encoding='utf-8-sig', newline='') as stream:
            saved = True
            writer = csv.DictWriter(stream, fieldnames=CSV_FIELDS)
            writer.writeheader()
            stream.flush()
            print(f'每轮数据保存至：{path}', flush=True)
            for trial in range(1, args.repeat + 1):
                order = cases if trial % 2 else tuple(reversed(cases))
                for position, case in enumerate(order, 1):
                    number = (trial - 1) * len(cases) + position
                    print(f'[进行中] {number}/{args.repeat * len(cases)} {TITLE[case]}', flush=True)
                    parse = parse_allocator if case == 'alloc' else parse_faults
                    report = run_command(args.qemu, kernel, f'membench {case}', parse, timeout=60)
                    writer.writerows(round_rows(trial, case, number, report))
                    stream.flush()
                    series[case].append(report)
                    show_round(trial, case, report)
                    print(f'[通过] 第 {trial} 轮：{TITLE[case]}', flush=True)
    except (OSError, RuntimeError) as exc:
        print(f'[失败] {exc}', flush=True)
        if saved:
            print(f'已完成轮次的数据仍保存在：{path}', flush=True)
        return 1
    summarize(series)
    print('仅当前版本的测量，不是与 main 的对照。')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
