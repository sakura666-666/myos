"""EastOS 进程生命周期、切换、稳态和压力专项。"""
import argparse
import csv
from datetime import datetime, timezone
from pathlib import Path
import re
from statistics import median

from qemu_session import run_command

CASES = {
    'lifecycle': ('sclife.elf', '进程生命周期', {101: '8 批 × 1 个子进程',
                                               102: '8 批 × 3 个子进程', 103: '8 批 × 7 个子进程',
                                               104: '父进程收尾'}),
    'pressure': ('scpressure.elf', '任务槽饱和与恢复', {111: '填满任务槽并验证超限拒绝',
                                                     112: '等待并回收 7 个子进程',
                                                     113: '恢复后重新创建和回收', 114: '父进程收尾'}),
    'yield': ('scyield.elf', '主动让出 CPU', {121: '7 个工作进程反复主动让出', 122: '父进程收尾'}),
    'steady': ('scsteady.elf', '持续 CPU 负载与同权公平性',
               {**{tag: f'稳定性窗口 {tag-130}/8' for tag in range(131, 139)}, 139: '父进程收尾'}),
}
WIN = ('id', 't0', 't1', 'yield', 'timer', 'yield_switch', 'timer_switch',
       'spawn_ok', 'spawn_fail', 'exits', 'reaped', 'spawn_enomem', 'slots_peak')
LAT = ('n', 'min', 'max', 'sum', 'p99_lo', 'p99_hi')
TASK = ('pid', 'dispatch', 'runtime', 'ready', 'status')
MARK = ('tag', 'pid', 'tick')
RESULT = ('result', 'free_before', 'free_after', 'limit')
KINDS = {
    'ready': '就绪到下一次进入用户态前',
    'yield': '主动切换：内核识别到下个进程进入用户态前',
    'timer': '时间片切换：内核识别到下个进程进入用户态前',
    'spawn': '创建并装载 ELF（成功）',
    'exit': '退出资源释放',
}
MAX_TASK_REPORT = 128
TICKS_PER_SECOND = 10_000_000
TICKS_PER_US = 10
WHOLE = 999


def records(output, marker, fields):
    prefix = f'[{marker}] '
    result = []
    for line in output.splitlines():
        if not line.startswith(prefix):
            continue
        tokens = line[len(prefix):].split()
        parts = [token.split('=', 1) for token in tokens]
        if (any(len(part) != 2 for part in parts)
                or tuple(part[0] for part in parts) != fields):
            raise ValueError(f'{marker} 字段不完整或顺序错误：{line}')
        row = {}
        for key, value in parts:
            if key == 'kind' and value in KINDS:
                row[key] = value
            elif key != 'kind' and re.fullmatch(r'-?\d+' if key in ('result', 'status') else r'\d+', value):
                row[key] = int(value)
            else:
                raise ValueError(f'{marker} 字段非法：{key}={value}')
        result.append(row)
    return result


def indexed(seq, key):
    data = {row[key]: row for row in seq}
    if len(data) != len(seq):
        raise ValueError(f'观测记录重复：{key}')
    return data


def parse(case, output):
    phase_titles = CASES[case][2]
    report = records(output, 'procbench', RESULT)
    if len(report) != 1:
        raise ValueError('缺少唯一的进程测试完成记录')
    report = report[0]
    if (report['result'] != 37 or not report['free_before']
            or report['free_before'] != report['free_after'] or report['limit'] != 8):
        raise ValueError(f'进程退出值、物理页回收或任务槽上限不符合预期：{report}')
    markers = records(output, 'procbench-mark', MARK)
    starts = [m['tick'] for m in markers]
    if ([m['tag'] for m in markers] != list(phase_titles) or any(m['pid'] != 1 for m in markers)
            or starts != sorted(starts)):
        raise ValueError('父进程阶段标签、数量或顺序不符')
    windows = indexed(records(output, 'procbench-window', WIN), 'id')
    labels = [0, *phase_titles]
    if set(windows) != {*labels, WHOLE}:
        raise ValueError('缺少或多出统计窗口')
    aggregate = windows[WHOLE]
    starts = [aggregate['t0'], *starts, aggregate['t1']]
    if starts != sorted(starts) or starts[0] == starts[-1]:
        raise ValueError('全程与分段时钟不一致')
    for i, label in enumerate(labels):
        w = windows[label]
        if (w['t0'], w['t1']) != (starts[i], starts[i + 1]):
            raise ValueError(f'窗口 {label} 不与来宾标记重合')
    for label, w in windows.items():
        if (w['yield_switch'] > w['yield'] or w['timer_switch'] > w['timer']
                or w['spawn_enomem'] > w['spawn_fail'] or w['slots_peak'] > report['limit']):
            raise ValueError(f'窗口 {label} 的调度或资源计数不自洽')
    for field in WIN[3:-1]:
        if sum(windows[label][field] for label in labels) != aggregate[field]:
            raise ValueError(f'全程计数无法由各窗口相加得到：{field}')
    if max(windows[label]['slots_peak'] for label in labels) != aggregate['slots_peak']:
        raise ValueError('任务槽峰值与各窗口不一致')

    latency = {label: {} for label in windows}
    for row in records(output, 'procbench-lat', ('id', 'kind', *LAT)):
        label, kind = row['id'], row['kind']
        if label not in windows or kind in latency[label]:
            raise ValueError(f'延迟类别重复或窗口不存在：{label}/{kind}')
        n, low, high, total, p99lo, p99hi = (row[key] for key in LAT)
        if (not n and any((low, high, total, p99lo, p99hi))
                or n and not (low <= high and n*low <= total <= n*high
                              and low <= p99lo <= p99hi <= high)):
            raise ValueError(f'延迟计数、极值、总量或 P99 区间不一致：{label}/{kind}')
        latency[label][kind] = row
    for label in windows:
        if set(latency[label]) != set(KINDS):
            raise ValueError(f'窗口 {label} 缺延迟记录')
    for kind in KINDS:
        total = latency[WHOLE][kind]
        parts = [latency[label][kind] for label in labels]
        observed = [row for row in parts if row['n']]
        combined = (sum(row['n'] for row in parts), sum(row['sum'] for row in parts),
                    min((row['min'] for row in observed), default=0),
                    max((row['max'] for row in observed), default=0))
        if combined != tuple(total[k] for k in ('n', 'sum', 'min', 'max')):
            raise ValueError(f'全程延迟无法由各窗口合并得到：{kind}')
    for label, w in windows.items():
        for kind, count in (('spawn', 'spawn_ok'), ('exit', 'exits'),
                            ('yield', 'yield_switch'), ('timer', 'timer_switch')):
            if latency[label][kind]['n'] != w[count]:
                raise ValueError(f'窗口 {label} 的 {kind} 延迟样本数与事件数不符')

    tasks = indexed(records(output, 'procbench-task', TASK), 'pid')
    expected_tasks = set(range(1, min(MAX_TASK_REPORT, aggregate['spawn_ok'] + 1) + 1))
    if set(tasks) != expected_tasks or any(t['status'] != 37 or not t['dispatch'] for t in tasks.values()):
        raise ValueError('每进程统计缺失，或发现未获 CPU／未正常退出的测试进程')
    if sum(t['runtime'] for t in tasks.values()) > aggregate['t1'] - aggregate['t0']:
        raise ValueError('单核累计运行时间超过全程时长')
    if len(tasks) == aggregate['spawn_ok'] + 1:
        if (sum(t['dispatch'] for t in tasks.values()) != latency[WHOLE]['ready']['n']
                or sum(t['ready'] for t in tasks.values()) != latency[WHOLE]['ready']['sum']):
            raise ValueError('逐进程派发量或就绪等待量与全程不一致')
    check_load(case, windows)
    return report, windows, latency, tasks


def check_load(case, windows):
    def need(label, **expected):
        bad = {key: windows[label][key] for key, value in expected.items()
               if windows[label][key] != value}
        if bad:
            raise ValueError(f'窗口 {label} 没完成规定负载：{bad}，应为 {expected}')

    total_ok = {'lifecycle': 88, 'pressure': 9, 'yield': 7, 'steady': 56}[case]
    total_fail = 4 if case == 'pressure' else 0
    need(WHOLE, spawn_ok=total_ok, reaped=total_ok, exits=total_ok+1,
         spawn_fail=total_fail, spawn_enomem=total_fail)
    if case == 'lifecycle':
        for label, count, slots in ((101, 8, 2), (102, 24, 4), (103, 56, 8)):
            need(label, spawn_ok=count, exits=count, reaped=count, slots_peak=slots)
    elif case == 'pressure':
        need(111, spawn_ok=7, spawn_fail=4, spawn_enomem=4, reaped=0, slots_peak=8)
        need(112, spawn_ok=0, reaped=7)
        if windows[111]['exits'] + windows[112]['exits'] != 7:
            raise ValueError('初始高压批次应退出 7 个子进程')
        need(113, spawn_ok=2, exits=2, reaped=2, slots_peak=2)
    elif case == 'yield':
        need(121, **{'yield': 896})
        if not windows[121]['yield_switch']:
            raise ValueError('主动让出未产生跨 PID 切换')
    else:
        for label in range(131, 139):
            need(label, spawn_ok=7, exits=7, reaped=7, slots_peak=8)
        if not windows[WHOLE]['timer_switch']:
            raise ValueError('持续 CPU 负载没有观察到跨 PID 时间片切换')


def us(ticks):
    return ticks / TICKS_PER_US


def rate(count, ticks):
    return count * TICKS_PER_SECOND / ticks if ticks else ''


def jain(counts):
    norm = sum(n*n for n in counts)
    return sum(counts)**2 / (len(counts) * norm) if norm else None


def steady_cohorts(tasks, latency):
    for epoch in range(8):
        pids = range(2 + 7 * epoch, 9 + 7 * epoch)
        counts = [tasks[pid]['dispatch'] for pid in pids]
        wait = latency[131 + epoch]['ready']
        yield dict(window=131 + epoch, pid_first=pids.start, pid_last=pids.stop - 1,
                   min_dispatch=min(counts), max_dispatch=max(counts), jain_dispatch=jain(counts),
                   p99_lo_us=us(wait['p99_lo']), p99_hi_us=us(wait['p99_hi']))


def show_result(case, parsed):
    report, windows, latency, tasks = parsed
    labels = {0: '准备', **CASES[case][2], WHOLE: '全程'}
    print(f"  父进程退出值 {report['result']}；空闲物理页 "
          f"{report['free_before']} → {report['free_after']}；任务槽上限 {report['limit']}")
    for label, title in labels.items():
        w = windows[label]
        ticks = w['t1'] - w['t0']
        switches = w['yield_switch'] + w['timer_switch']
        print(f"  {title}：{us(ticks):.1f} μs，任务槽峰值 {w['slots_peak']}；"
              f"创建成功／失败 {w['spawn_ok']}/{w['spawn_fail']}（ENOMEM {w['spawn_enomem']}），"
              f"退出 {w['exits']}（父进程也计入），父进程回收子进程 {w['reaped']}")
        print(f"    调度事件（触发／跨 PID）：主动 {w['yield']}/{w['yield_switch']}，"
              f"时间片 {w['timer']}/{w['timer_switch']}")
        if ticks:
            print(f"    每秒：创建 {rate(w['spawn_ok'], ticks):.1f}，回收 {rate(w['reaped'], ticks):.1f}，"
                  f"主动＋时间片切换 {rate(switches, ticks):.1f} 次")
        for name, title in KINDS.items():
            s = latency[label][name]
            if not s['n']:
                print(f"    {title}：未触发（0 样本）")
                continue
            print(f"    {title}：最小／均值／最大 "
                  f"{us(s['min']):.1f}/{us(s['sum']/s['n']):.1f}/{us(s['max']):.1f} μs，"
                  f"P99 [{us(s['p99_lo']):.1f}, {us(s['p99_hi']):.1f}] μs（{s['n']} 样本）")
    print('  每进程数据（就绪累计与用户进入—陷入返回累计）：')
    for pid, t in sorted(tasks.items()):
        print(f"    PID {pid}：被选中 {t['dispatch']} 次，"
              f"运行窗口累计 {us(t['runtime']):.1f} μs，"
              f"就绪等待累计 {us(t['ready']):.1f} μs，退出 {t['status']}")
    if case == 'steady':
        print('  各批次同负载工作进程的派发次数分布（不等同 CPU 份额）：')
        for row in steady_cohorts(tasks, latency):
            print(f"    窗口 {row['window']-130}，PID {row['pid_first']}–{row['pid_last']}："
                  f"{row['min_dispatch']}–{row['max_dispatch']} 次，Jain 指数 {row['jain_dispatch']:.4f}")
    print(flush=True)


FIELDS = ('round', 'case', 'record', 'window', 'pid', 'kind',
          *WIN[1:], 'duration_ticks', 'duration_us', 'spawn_per_s', 'reap_per_s',
          'yield_switch_per_s', 'timer_switch_per_s', *LAT, 'mean_us',
          'p99_lo_us', 'p99_hi_us', *TASK[1:], 'runtime_us', 'ready_us', *RESULT,
          'pid_first', 'pid_last', 'min_dispatch', 'max_dispatch', 'jain_dispatch')


def csv_rows(round_number, case, parsed):
    report, windows, latency, tasks = parsed
    common = {'round': round_number, 'case': case}
    yield dict(common, record='result', **report)
    for label, w in windows.items():
        ticks = w['t1'] - w['t0']
        yield dict(common, record='window', window=label, **{k: w[k] for k in WIN[1:]},
                   duration_ticks=ticks, duration_us=us(ticks), spawn_per_s=rate(w['spawn_ok'], ticks),
                   reap_per_s=rate(w['reaped'], ticks), yield_switch_per_s=rate(w['yield_switch'], ticks),
                   timer_switch_per_s=rate(w['timer_switch'], ticks))
        for name, s in latency[label].items():
            yield dict(common, record='latency', window=label, kind=name,
                       **{k: s[k] for k in LAT}, mean_us=us(s['sum']/s['n']) if s['n'] else '',
                       p99_lo_us=us(s['p99_lo']) if s['n'] else '',
                       p99_hi_us=us(s['p99_hi']) if s['n'] else '')
    for t in tasks.values():
        yield dict(common, record='task', **t, runtime_us=us(t['runtime']), ready_us=us(t['ready']))
    if case == 'steady':
        for row in steady_cohorts(tasks, latency):
            yield dict(common, record='cohort', **row)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    parser.add_argument('--kernel', type=Path, default=Path('build/kernel.elf'))
    parser.add_argument('--repeat', type=int, default=5)
    parser.add_argument('--case', choices=CASES)
    parser.add_argument('--csv', type=Path)
    args = parser.parse_args()
    kernel = args.kernel.resolve()
    if args.repeat < 1:
        parser.error('--repeat 必须大于 0')
    if not kernel.is_file() or not kernel.with_name('boot.tar').is_file():
        parser.error('找不到 kernel.elf 或 boot.tar，请先运行 make')

    cases = (args.case,) if args.case else tuple(CASES)
    stamp = datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
    path = args.csv or kernel.parent / f'proc-bench-{stamp}.csv'
    stored = False
    summary = {case: [] for case in cases}
    print('进程专项：单核 QEMU、10 MHz 来宾时钟；不测多核扩展或异优先级。', flush=True)
    try:
        with path.open('x', encoding='utf-8-sig', newline='') as stream:
            stored = True
            writer = csv.DictWriter(stream, fieldnames=FIELDS)
            writer.writeheader()
            stream.flush()
            print(f'进程专项逐轮数据：{path}', flush=True)
            for round_number in range(1, args.repeat + 1):
                order = cases if round_number % 2 else tuple(reversed(cases))
                for case in order:
                    elf, title, _ = CASES[case]
                    print(f'\n[进行中] 进程专项第 {round_number}/{args.repeat} 轮 · {title}', flush=True)
                    parsed = run_command(args.qemu, kernel, f'procbench {elf}',
                                         lambda output: parse(case, output), timeout=120)
                    writer.writerows(csv_rows(round_number, case, parsed))
                    stream.flush()
                    show_result(case, parsed)
                    summary[case].append(parsed)
                    print(f'[通过] 进程专项第 {round_number} 轮 · {title}', flush=True)
    except (OSError, RuntimeError) as exc:
        print(f'[失败] {exc}', flush=True)
        if stored:
            print(f'已完成用例的数据仍保存在：{path}', flush=True)
        return 1

    print('\n跨轮摘要（中位数，P99 区间由各轮单独报告，不拼成总体 P99）')
    for case, runs in summary.items():
        totals = [w[WHOLE] for _, w, _, _ in runs]
        ticks = [w['t1'] - w['t0'] for w in totals]
        def throughput(field):
            return median(rate(w[field], t) for w, t in zip(totals, ticks))
        print(f'  {CASES[case][1]}：全程 {us(median(ticks)):.1f} μs；'
              f'每秒创建 {throughput("spawn_ok"):.1f}，回收 {throughput("reaped"):.1f}，'
              f'主动切换 {throughput("yield_switch"):.1f}，时间片切换 {throughput("timer_switch"):.1f}')
    print('切换时间不含完整陷入和返回，也不等于纯汇编寄存器切换；全程速率含该工作负载的等待。')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
