"""EastOS 文件系统：校验串口记录、按轮显示并保存 CSV。"""
import argparse
import csv
from datetime import datetime, timezone
from pathlib import Path
import re
from statistics import median

from qemu_session import run_command

TIMEBASE = 10_000_000
CASES = {
    'io': ('fsseq.elf', '顺序带宽与小块 I/O'),
    'meta': ('fsmeta.elf', '元数据操作'),
    'mixed': ('fsmixed.elf', '混合负载与短时持续性能'),
}
WINDOWS = tuple(f'mix{i:02d}' for i in range(1, 9))
MIX_PHASES = (*WINDOWS, 'mixall')
EXPECTED = {
    'io': {(phase, op): (1024, 1024 * size)
           for phase, size in [('seq', 1024), ('small', 64)] for op in ('read', 'write')},
    'meta': {('meta', op): (n, 0) for op, n in [('create', 15), ('open', 2048), ('miss', 2048)]},
    'mixed': {(phase, op): (n * factor, n * size * factor)
              for phase in MIX_PHASES for factor in (8 if phase == 'mixall' else 1,)
              for op, n, size in [('read64', 384, 64), ('read1024', 384, 1024),
                                  ('write64', 128, 64), ('write1024', 128, 1024)]},
}
OP_FIELDS = ('n', 'bytes', 'ticks', 'min', 'max', 'sum', 'p99_lo', 'p99_hi', 'p999_lo', 'p999_hi')
OP_ROW = re.compile(r'\[fsbench-op\] phase=(\w+) op=(\w+) ' +
                    ' '.join(fr'{k}=(\d+)' for k in OP_FIELDS))
PHASE_ROW = re.compile(r'\[fsbench-phase\] phase=(\w+) ticks=(\d+)')
OP_NAMES = {
    'read': '读', 'write': '写', 'create': '创建', 'open': '打开已有文件',
    'miss': '查找不存在文件（预期 ENOENT）',
    'read64': '读 64 B', 'read1024': '读 1 KiB',
    'write64': '写 64 B', 'write1024': '写 1 KiB',
}
PHASE_NAMES = {'seq': '按文件编号整文件访问', 'small': '小块／伪随机文件顺序',
               'meta': '元数据', 'mixall': '混合八窗合并'}


def title(phase):
    return PHASE_NAMES.get(phase, f'混合窗口 {phase[-2:]}')


def parse(case, output):
    lines = [s.strip() for s in output.splitlines()]
    if (lines.count('[fsbench] result=37') != 1 or lines.count('[run] result=37') != 1
            or sum(s.startswith('[fsbench]') for s in lines) != 1
            or sum(s.startswith('[run]') for s in lines) != 1):
        raise ValueError('未收到唯一的来宾正确性标记和退出码 37')
    rows = {}
    walls = {}
    for line in lines:
        if line.startswith('[fsbench-op]'):
            match = OP_ROW.fullmatch(line)
            if not match:
                raise ValueError(f'操作记录格式错误：{line}')
            phase, op, *fields = match.groups()
            key = (phase, op)
            if key in rows:
                raise ValueError(f'操作记录重复：{phase}/{op}')
            row = dict(zip(OP_FIELDS, map(int, fields)))
            if EXPECTED[case].get(key) != (row['n'], row['bytes']):
                raise ValueError(f'负载次数或字节数不正确：{phase}/{op}')
            n, _, ticks, lo, hi, total, p99lo, p99hi, p999lo, p999hi = (row[k] for k in OP_FIELDS)
            if not (ticks > 0 and ticks == total and n * lo <= total <= n * hi
                    and lo <= p99lo <= p99hi <= hi and lo <= p999lo <= p999hi <= hi
                    and p99lo <= p999hi
                    and (n >= 100 or p99lo == p99hi == hi)
                    and (n >= 1000 or p999lo == p999hi == hi)):
                raise ValueError(f'时钟、延迟范围或百分位不自洽：{phase}/{op}')
            rows[key] = row
        elif line.startswith('[fsbench-phase]'):
            match = PHASE_ROW.fullmatch(line)
            if not match or match[1] in walls or not int(match[2]):
                raise ValueError(f'窗口记录非法或重复：{line}')
            walls[match[1]] = int(match[2])
    if set(rows) != set(EXPECTED[case]):
        raise ValueError(f'缺少或多出操作记录：{sorted(set(EXPECTED[case]) ^ set(rows))}')
    if set(walls) != (set(MIX_PHASES) if case == 'mixed' else set()):
        raise ValueError('混合负载窗口记录不完整或多出非预期窗口')
    for phase, elapsed in walls.items():
        if sum(row['sum'] for (item, _), row in rows.items() if item == phase) > elapsed:
            raise ValueError(f'窗口时间小于该单核窗口的操作累计耗时：{phase}')
    if case == 'mixed':
        if walls['mixall'] != sum(walls[w] for w in WINDOWS):
            raise ValueError('八窗合计用时与分窗不一致')
        for phase, op in EXPECTED[case]:
            if phase != 'mixall':
                continue
            parts = [rows[w, op] for w in WINDOWS]
            all_ops = rows[phase, op]
            if (sum(p['sum'] for p in parts), min(p['min'] for p in parts), max(p['max'] for p in parts)) != (
                    all_ops['sum'], all_ops['min'], all_ops['max']):
                raise ValueError(f'八窗合并延迟计数与分窗不一致：{op}')
    return rows, walls


def rate(amount, ticks):
    return amount * TIMEBASE / ticks


def us(ticks):
    return ticks / 10


def percentile(row, key, min_n):
    n = row['n']
    if n < min_n:
        return f'样本不足（{n}<{min_n}，最近秩落在最大值）'
    return f'{us(row[key + "_lo"]):.1f}–{us(row[key + "_hi"]):.1f} μs'


def totals(rows, walls):
    for phase in MIX_PHASES:
        if phase not in walls:
            continue
        subset = [row for (tag, _), row in rows.items() if tag == phase]
        yield phase, {'n': sum(r['n'] for r in subset), 'bytes': sum(r['bytes'] for r in subset),
                      'ticks': walls[phase]}


def show_report(rows, walls):
    for (phase, op), row in rows.items():
        r = rate(row['n'], row['ticks'])
        bw = f'，{rate(row["bytes"], row["ticks"]) / 1e6:.3f} MB/s' if row['bytes'] else ''
        suffix = f'逻辑 IOPS {r:.1f}' if row['bytes'] else f'{r:.1f} ops/s'
        print(f'  {title(phase)} · {OP_NAMES[op]}：{row["n"]} 次，{row["bytes"]} 字节，'
              f'{suffix}{bw}（调用累计，不是端到端；{us(row["ticks"]):.1f} μs）')
        print(f'    延迟最小／平均／最大 '
              f'{us(row["min"]):.1f}/{us(row["sum"] / row["n"]):.1f}/{us(row["max"]):.1f} μs；'
              f'P99 {percentile(row, "p99", 100)}；P99.9 {percentile(row, "p999", 1000)}')
    for phase, row in totals(rows, walls):
        print(f'  {title(phase)} 端到端（读 75%／写 25%）：{us(row["ticks"]):.1f} μs，'
              f'{rate(row["n"], row["ticks"]):.1f} 逻辑 IOPS，'
              f'{rate(row["bytes"], row["ticks"]) / 1e6:.3f} MB/s')
    print(flush=True)


CSV_FIELDS = ('round', 'case', 'record', 'phase', 'op', 'denominator', *OP_FIELDS,
              'elapsed_us', 'ops_per_s', 'mb_per_s', 'min_us', 'mean_us', 'max_us',
              'p99_lo_us', 'p99_hi_us', 'p999_lo_us', 'p999_hi_us', 'p99_enough', 'p999_enough')


def csv_rows(trial, case, rows, walls):
    def metrics(row):
        return dict(elapsed_us=us(row['ticks']), ops_per_s=rate(row['n'], row['ticks']),
                    mb_per_s=rate(row['bytes'], row['ticks']) / 1e6 if row['bytes'] else '')
    for (phase, op), row in rows.items():
        yield dict(round=trial, case=case, record='operation', phase=phase, op=op,
                   denominator='sum_op_ticks', **row, **metrics(row),
                   min_us=us(row['min']), mean_us=us(row['sum'] / row['n']),
                   max_us=us(row['max']), p99_lo_us=us(row['p99_lo']), p99_hi_us=us(row['p99_hi']),
                   p999_lo_us=us(row['p999_lo']), p999_hi_us=us(row['p999_hi']),
                   p99_enough=int(row['n'] >= 100), p999_enough=int(row['n'] >= 1000))
    for phase, row in totals(rows, walls):
        yield dict(round=trial, case=case, record='mixed_total', phase=phase, op='all',
                   denominator='window_sum' if phase == 'mixall' else 'window', **row, **metrics(row))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    parser.add_argument('--kernel', type=Path, default=Path('build/kernel.elf'))
    parser.add_argument('--repeat', type=int, default=5)
    parser.add_argument('--case', choices=CASES)
    parser.add_argument('--csv', type=Path)
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error('--repeat 必须大于 0')
    kernel = args.kernel.resolve()
    if not kernel.is_file() or not kernel.with_name('boot.tar').is_file():
        parser.error('找不到 kernel.elf 或 boot.tar，请先运行 make')
    cases = (args.case,) if args.case else tuple(CASES)
    stamp = datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
    path = args.csv or kernel.parent / f'fs-bench-{stamp}.csv'
    opened = False
    series = {}
    print('文件系统专项：单核、根目录按容量按需增长、文件按 1 KiB 块按需分配；读走块缓存，写包括同步写盘。')
    print('IOPS 是来宾用户层文件读写次数／秒，不是物理设备请求数。MB/s 使用十进制。', flush=True)
    try:
        with path.open('x', encoding='utf-8-sig', newline='') as stream:
            opened = True
            writer = csv.DictWriter(stream, fieldnames=CSV_FIELDS)
            writer.writeheader()
            stream.flush()
            print(f'文件专项逐轮数据：{path}', flush=True)
            for trial in range(1, args.repeat + 1):
                order = cases if trial % 2 else tuple(reversed(cases))
                for case in order:
                    elf, name = CASES[case]
                    print(f'\n[进行中] 文件专项第 {trial}/{args.repeat} 轮 · {name}', flush=True)
                    rows, walls = run_command(args.qemu, kernel, f'run {elf}',
                                              lambda output: parse(case, output), timeout=120)
                    writer.writerows(csv_rows(trial, case, rows, walls))
                    stream.flush()
                    show_report(rows, walls)
                    print(f'[通过] 文件专项第 {trial} 轮 · {name}', flush=True)
                    for (phase, op), row in rows.items():
                        series.setdefault((case, phase, op), []).append(row)
                    for phase, row in totals(rows, walls):
                        series.setdefault((case, phase, 'all'), []).append(row)
    except (OSError, RuntimeError) as exc:
        print(f'[失败] {exc}', flush=True)
        if opened:
            print(f'已完成用例的数据仍保存在：{path}', flush=True)
        return 1

    print('\n跨轮速率中位数（延迟尾部不跨轮平均）')
    for (case, phase, op), rows in series.items():
        if case == 'mixed' and op != 'all':
            continue
        rr = median(rate(row['n'], row['ticks']) for row in rows)
        bb = median(rate(row['bytes'], row['ticks']) / 1e6 for row in rows)
        print(f'  {title(phase)} · {OP_NAMES.get(op, "合计")}：{rr:.1f} 次／秒'
              + (f'，{bb:.3f} MB/s' if bb else ''))
    print('未测：删除、stat、目录遍历吞吐、随机文件内偏移、物理盘读和长时压力退化。')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
