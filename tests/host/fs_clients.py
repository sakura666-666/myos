"""EastOS 单核文件系统：1／2／4 个本机进程的并发吞吐。"""
import argparse
import csv
from datetime import datetime, timezone
from pathlib import Path
import re
from statistics import median

from qemu_session import run_command

CLIENTS = (1, 2, 4)
CLOCK_HZ = 10_000_000
WINDOW_TICKS = CLOCK_HZ // 2
GUARD_TICKS = CLOCK_HZ // 10
LINE = re.compile(
    r'\[fsclient\] pid=(\d+) begin=(\d+) end=(\d+) first=(\d+) work_end=(\d+) batches=(\d+)')
FIELDS = ('round', 'configured_clients', 'record', 'pid', 'begin_tick', 'end_tick',
          'first_tick', 'work_end_tick', 'start_lag_us', 'batches', 'read_ops',
          'write_ops', 'payload_bytes', 'ops_per_second', 'mib_per_second',
          'vs_one_client', 'efficiency_vs_linear')


def parse(text, count):
    lines = [line.strip() for line in text.splitlines()]
    if lines.count('[run] result=37') != 1:
        raise ValueError('父进程未完成全部子进程文件读回、校验及回收')
    raw = [tuple(map(int, m.groups())) for line in lines if (m := LINE.fullmatch(line))]
    if len(raw) != count or {r[0] for r in raw} != set(range(2, count + 2)):
        raise ValueError('并发进程的统计缺失或重复')
    spans = {(r[1], r[2]) for r in raw}
    if len(spans) != 1:
        raise ValueError('各客户端没有使用同一个测量窗口')
    begin, end = next(iter(spans))
    if end - begin != WINDOW_TICKS:
        raise ValueError('共享测量窗口不是 0.5 秒')
    if any(not (begin <= first < end <= work_end < end + GUARD_TICKS and batches > 0)
           for _, _, _, first, work_end, batches in raw):
        raise ValueError('至少一个客户端没有在测量窗口交付有效样本，或越过静默期')
    return begin, end, sorted(raw)


def counts(batches, ticks):
    reads, writes = batches * 7, batches
    total = (reads + writes) * 64
    return dict(batches=batches, read_ops=reads, write_ops=writes, payload_bytes=total,
                ops_per_second=(reads + writes) * CLOCK_HZ / ticks,
                mib_per_second=total * CLOCK_HZ / (ticks * 1024**2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    parser.add_argument('--kernel', type=Path, default=Path('build/kernel.elf'))
    parser.add_argument('--repeat', type=int, default=5)
    args = parser.parse_args()
    kernel = args.kernel.resolve()
    if args.repeat < 1:
        parser.error('--repeat 必须大于 0')
    if not kernel.is_file() or not kernel.with_name('boot.tar').is_file():
        parser.error('找不到 kernel.elf 或 boot.tar，请先运行 make')
    stamp = datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
    path = kernel.parent / f'fs-clients-{stamp}.csv'
    history = {c: [] for c in CLIENTS}
    print('单核本地并发：不同进程使用各自文件；同一 0.5 秒窗口，按已完成的 7 读 1 写批次计数。', flush=True)
    try:
        with path.open('x', encoding='utf-8-sig', newline='') as stream:
            writer = csv.DictWriter(stream, fieldnames=FIELDS)
            writer.writeheader()
            stream.flush()
            print(f'本地并发逐轮数据：{path}', flush=True)
            for trial in range(1, args.repeat + 1):
                totals = {}
                order = CLIENTS if trial % 2 else CLIENTS[::-1]
                for count in order:
                    print(f'[进行中] 并发第 {trial}/{args.repeat} 轮 · {count} 个本机进程', flush=True)
                    begin, end, records = run_command(
                        args.qemu, kernel, f'run fscl{count}.elf', lambda out: parse(out, count), timeout=60)
                    common = dict(round=trial, configured_clients=count, begin_tick=begin, end_tick=end)
                    for pid, _, _, first, work_end, batches in records:
                        row = counts(batches, end - begin)
                        lag = (first - begin) / 10
                        writer.writerow(dict(common, record='task', pid=pid, first_tick=first,
                                             work_end_tick=work_end, start_lag_us=lag, **row))
                        print(f"  PID {pid}：读 {row['read_ops']}，写 {row['write_ops']}，"
                              f"{row['ops_per_second']:.1f} 操作/秒；晚于窗口起点 {lag:.1f} μs")
                    total = counts(sum(r[-1] for r in records), end - begin)
                    writer.writerow(dict(common, record='total', **total))
                    stream.flush()
                    totals[count] = total['ops_per_second']
                    history[count].append(totals[count])
                    print(f"[通过] {count} 个进程：合计 {totals[count]:.1f} 操作/秒，"
                          f"{total['mib_per_second']:.3f} MiB/s", flush=True)
                for count in (2, 4):
                    ratio = totals[count] / totals[1]
                    writer.writerow(dict(round=trial, configured_clients=count, record='scale',
                                         vs_one_client=ratio, efficiency_vs_linear=ratio/count))
                    print(f'  {count} 对 1 个进程：吞吐 {ratio:.3f}×，相对线性参考 {ratio/count:.1%}')
                stream.flush()
    except (OSError, RuntimeError) as exc:
        print(f'[失败] 本地并发：{exc}，已完成记录见 {path}', flush=True)
        return 1
    print('本地进程并发跨轮吞吐中位数：', flush=True)
    for count, values in history.items():
        print(f'  {count} 个进程：{median(values):.1f} 操作/秒')
    print('含本地打开／读写／关闭和调度等待；不是多核、多节点或块设备 IOPS。')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
