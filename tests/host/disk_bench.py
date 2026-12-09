"""EastOS QEMU 专用临时数据盘：顺序、随机、混合 I/O 微基准。"""
import argparse
import csv
from datetime import datetime, timezone
from pathlib import Path
import re
from statistics import median

from qemu_session import run_command

TIMEBASE = 10_000_000
OP_FIELDS = ('n', 'bytes', 'ticks', 'min', 'max', 'sum', 'p99_lo', 'p99_hi', 'p999_lo', 'p999_hi')
OP_ROW = re.compile(r'\[diskbench-op\] phase=(\w+) op=(\w+) ' +
                    ' '.join(fr'{k}=(\d+)' for k in OP_FIELDS))
PHASE_ROW = re.compile(r'\[diskbench-phase\] phase=(\w+) ticks=(\d+)')
VERIFY_ROW = re.compile(r'\[diskbench-verify\] bytes=(\d+) checksum=(\d+)')
OP_NAMES = {'read': '读', 'write': '写', 'all': '合计'}
CASES = {'seq': ('64 KiB 顺序读写', 64 * 1024),
         'rand4': ('4 KiB 随机读写', 4 * 1024),
         'rand8': ('8 KiB 随机读写', 8 * 1024),
         'mixed': ('4 KiB 混合与持续负载', 4 * 1024),
         'soak': ('4 KiB 混合持续压测（8×5 秒）', 4 * 1024)}
DEFAULT_CASES = ('seq', 'rand4', 'rand8', 'mixed')
WINDOWS = tuple(f'mix{i:02d}' for i in range(1, 9))
CSV_FIELDS = ('round', 'case', 'record', 'phase', 'op', 'denominator', *OP_FIELDS,
              'elapsed_us', 'iops', 'mb_per_s', 'min_us', 'mean_us', 'max_us',
              'p99_lo_us', 'p99_hi_us', 'p999_lo_us', 'p999_hi_us', 'p99_enough', 'p999_enough',
              'qd', 'checked_bytes', 'checksum')


def rate(amount, ticks):
    return amount * TIMEBASE / ticks


def us(ticks):
    return ticks / 10


def percentile(row, key, min_n):
    if row['n'] < min_n:
        return f'样本不足（{row["n"]}<{min_n}，最近秩为最大值）'
    return f'{us(row[key + "_lo"]):.1f}–{us(row[key + "_hi"]):.1f} μs'


def metrics_line(row, unit):
    return (f'{row["n"]} 请求、{row["bytes"]} 字节，'
            f'{rate(row["n"], row["ticks"]):.1f} IOPS，'
            f'{rate(row["bytes"], row["ticks"]) / 1e6:.3f} MB/s'
            f'（{unit}；{us(row["ticks"]):.1f} μs）')


def metrics(row):
    return dict(elapsed_us=us(row['ticks']), iops=rate(row['n'], row['ticks']),
                mb_per_s=rate(row['bytes'], row['ticks']) / 1e6)


def expected(case):
    if case not in ('mixed', 'soak'):
        return {(case, op): 1024 for op in ('read', 'write')}
    return {(phase, op): None if case == 'soak' else n * (8 if phase == 'mixall' else 1)
            for phase in (*WINDOWS, 'mixall') for op, n in [('read', 768), ('write', 256)]}


def parse(case, output):
    lines = [line.strip() for line in output.splitlines()]
    status = [s for s in lines if s.startswith('[diskbench]')]
    if status != [f'[diskbench] PASS case={case} qd=1 sector=65536 sectors=65536']:
        raise ValueError(f'通过标记或测试区／QD 不符：{status}')
    rows, walls, verified = {}, {}, []
    layout = expected(case)
    size = CASES[case][1]
    for line in lines:
        if line.startswith('[diskbench-op]'):
            match = OP_ROW.fullmatch(line)
            if not match:
                raise ValueError(f'请求记录格式不符：{line}')
            phase, op, *fields = match.groups()
            key = phase, op
            row = dict(zip(OP_FIELDS, map(int, fields)))
            n, size_sum, ticks, lo, hi, total, p99lo, p99hi, p999lo, p999hi = (row[k] for k in OP_FIELDS)
            if (key in rows or key not in layout or size_sum != n * size or not n
                    or (layout[key] is not None and layout[key] != n)):
                raise ValueError(f'请求记录重复或次数／字节不正确：{phase}/{op}')
            if not (ticks > 0 and ticks == total and n * lo <= total <= n * hi
                    and lo <= p99lo <= p99hi <= hi and lo <= p999lo <= p999hi <= hi
                    and p99lo <= p999hi and (n >= 100 or p99lo == p99hi == hi)
                    and (n >= 1000 or p999lo == p999hi == hi)):
                raise ValueError(f'时钟、延迟范围或百分位不自洽：{phase}/{op}')
            rows[key] = row
        elif line.startswith('[diskbench-phase]'):
            match = PHASE_ROW.fullmatch(line)
            if not match or match[1] in walls or not int(match[2]):
                raise ValueError(f'窗口记录非法或重复：{line}')
            walls[match[1]] = int(match[2])
        elif line.startswith('[diskbench-verify]'):
            match = VERIFY_ROW.fullmatch(line)
            if not match:
                raise ValueError(f'回读校验记录异常：{line}')
            verified.append(tuple(map(int, match.groups())))
    if rows.keys() != layout.keys():
        raise ValueError(f'缺少操作记录：{sorted(layout.keys() - rows.keys())}')
    mixed = case in ('mixed', 'soak')
    if set(walls) != ({*WINDOWS, 'mixall'} if mixed else {case}):
        raise ValueError('阶段计时记录不完整或多出了阶段')
    if mixed:
        if walls['mixall'] != sum(walls[phase] for phase in WINDOWS):
            raise ValueError('混合总时长不等于八个窗口时长之和')
        for phase in WINDOWS:
            if rows[phase, 'read']['n'] != 3 * rows[phase, 'write']['n']:
                raise ValueError(f'读写比例不是 3:1：{phase}')
            if case == 'soak' and walls[phase] < 5 * TIMEBASE:
                raise ValueError(f'持续压测窗口不足 5 秒：{phase}')
        for op in ('read', 'write'):
            part = [rows[phase, op] for phase in WINDOWS]
            whole = rows['mixall', op]
            if (whole['n'] != sum(row['n'] for row in part)
                    or whole['sum'] != sum(row['sum'] for row in part)
                    or whole['min'] != min(row['min'] for row in part)
                    or whole['max'] != max(row['max'] for row in part)):
                raise ValueError(f'混合汇总无法由各窗口合并得到：{op}')
    for phase, elapsed in walls.items():
        if sum(rows[phase, op]['sum'] for op in ('read', 'write')) > elapsed:
            raise ValueError(f'单队列请求累计耗时超过阶段墙钟：{phase}')
    phase = 'mixall' if mixed else case
    read = rows[phase, 'read']['bytes']
    lower, upper = (read + size, read + min(8192, rows[phase, 'write']['n']) * size) if mixed else (read, read)
    if (len(verified) != 1 or not lower <= verified[0][0] <= upper
            or verified[0][0] % size or verified[0][1] >= 2**64):
        raise ValueError('回读校验量与已测 I/O 不一致')
    return rows, walls, verified[0]


def totals(rows, walls):
    for phase, ticks in walls.items():
        a, b = (rows[phase, op] for op in ('read', 'write'))
        yield phase, {'n': a['n'] + b['n'], 'bytes': a['bytes'] + b['bytes'], 'ticks': ticks}


def phase_name(phase):
    if phase in CASES:
        return CASES[phase][0]
    if phase == 'mixall':
        return '混合八窗汇总'
    return f'混合窗口 {phase[-2:]}'


def show_report(rows, walls, verified):
    for phase, window in totals(rows, walls):
        print(f'  {phase_name(phase)} · {metrics_line(window, "完整阶段")}')
        for op in ('read', 'write'):
            row = rows[phase, op]
            print(f'    {OP_NAMES[op]} · {metrics_line(row, "请求计时累计")}')
            print(f'      延迟最小／平均／最大 '
                  f'{us(row["min"]):.1f}/{us(row["sum"] / row["n"]):.1f}/{us(row["max"]):.1f} μs；'
                  f'P99 {percentile(row, "p99", 100)}；P99.9 {percentile(row, "p999", 1000)}')
    print(f'  已校验回读 {verified[0]} 字节（含窗外校验），校验摘要 0x{verified[1]:016x}', flush=True)


def csv_rows(trial, case, rows, walls, verified):
    common = dict(round=trial, case=case, qd=1)
    for (phase, op), row in rows.items():
        yield dict(common, record='request', phase=phase, op=op,
                   denominator='sum_request_ticks', **row, **metrics(row),
                   min_us=us(row['min']), mean_us=us(row['sum'] / row['n']), max_us=us(row['max']),
                   p99_lo_us=us(row['p99_lo']), p99_hi_us=us(row['p99_hi']),
                   p999_lo_us=us(row['p999_lo']), p999_hi_us=us(row['p999_hi']),
                   p99_enough=int(row['n'] >= 100), p999_enough=int(row['n'] >= 1000))
    for phase, row in totals(rows, walls):
        check = (dict(checked_bytes=verified[0], checksum=f'0x{verified[1]:016x}')
                 if phase in (case, 'mixall') else {})
        yield dict(common, record='window', phase=phase, op='all',
                   denominator='window_sum_ticks' if phase == 'mixall' else 'window_ticks',
                   **row, **metrics(row), **check)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    parser.add_argument('--kernel', type=Path, default=Path('build/kernel.elf'))
    parser.add_argument('--repeat', type=int, default=5)
    parser.add_argument('--case', choices=CASES, help='soak 为额外 40 秒持续负载，默认不跑')
    parser.add_argument('--csv', type=Path)
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error('--repeat 必须大于 0')
    kernel = args.kernel.resolve()
    if not kernel.is_file() or not kernel.with_name('boot.tar').is_file():
        parser.error('找不到 kernel.elf 或 boot.tar，请先运行 make')
    cases = (args.case,) if args.case else DEFAULT_CASES
    stamp = datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
    path = args.csv or kernel.parent / f'disk-bench-{stamp}.csv'
    opened = False
    series = {}
    print('磁盘专项：QEMU VirtIO、同步单请求（QD=1）、独占新建临时镜像；不测试宿主机磁盘设备。')
    print('MB/s 为十进制。请求速率只除请求累计耗时；完整阶段还含缓冲区准备和内容校验。', flush=True)
    try:
        with path.open('x', encoding='utf-8-sig', newline='') as stream:
            opened = True
            writer = csv.DictWriter(stream, fieldnames=CSV_FIELDS)
            writer.writeheader()
            stream.flush()
            print(f'磁盘专项逐轮数据：{path}', flush=True)
            for trial in range(1, args.repeat + 1):
                order = cases if trial % 2 else tuple(reversed(cases))
                for case in order:
                    print(f'\n[进行中] 磁盘专项第 {trial}/{args.repeat} 轮 · {CASES[case][0]}', flush=True)
                    rows, walls, verified = run_command(args.qemu, kernel, f'diskbench {case}',
                                                       lambda out: parse(case, out),
                                                       timeout=180, disk_bench=True)
                    writer.writerows(csv_rows(trial, case, rows, walls, verified))
                    stream.flush()
                    show_report(rows, walls, verified)
                    for key, row in rows.items():
                        series.setdefault(key, []).append(row)
                    for phase, row in totals(rows, walls):
                        series.setdefault((phase, 'all'), []).append(row)
                    print(f'[通过] 磁盘专项第 {trial} 轮 · {CASES[case][0]}', flush=True)
    except (OSError, RuntimeError) as exc:
        print(f'[失败] {exc}', flush=True)
        if opened:
            print(f'已完成用例的数据仍保存在：{path}', flush=True)
        return 1

    print('\n跨轮速率中位数（各轮 P99/P99.9 不合并）：')
    for (phase, op), rows in series.items():
        if phase in WINDOWS:
            continue
        iops = median(rate(row['n'], row['ticks']) for row in rows)
        mbps = median(rate(row['bytes'], row['ticks']) / 1e6 for row in rows)
        unit = '完整阶段' if op == 'all' else '请求计时累计'
        print(f'  {phase_name(phase)} · {OP_NAMES[op]}（{unit}）：{iops:.1f} IOPS，{mbps:.3f} MB/s')
    print('窗口测试不代表真实介质热降速、寿命、RAID 或高队列深度。')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
