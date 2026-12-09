"""内存策略专项：冷热页、批量预读 A/B、跨进程干扰。"""
import argparse
import csv
from datetime import datetime, timezone
from pathlib import Path
import re
from statistics import median

from qemu_session import run_command

# 仅改变一个变量：同一访问序列，运行时启用／禁用批量换入。
CASES = {
    'hot': ('membhot.elf', True, (100, 101, 102, 103), '冷热页'),
    'adj_batch': ('membadj.elf', True, (200, 201, 202), '相邻访问／批量'),
    'adj_single': ('membadj.elf', False, (200, 201, 202), '相邻访问／单页'),
    'skip_batch': ('membskip.elf', True, (200, 201, 202), '跳过邻页／批量'),
    'skip_single': ('membskip.elf', False, (200, 201, 202), '跳过邻页／单页'),
    'transition_batch': ('memphase.elf', True, (500, 501, 502, 503), '阶段切换／批量'),
    'transition_single': ('memphase.elf', False, (500, 501, 502, 503), '阶段切换／单页'),
    'steady_batch': ('memsteady.elf', True, (600, 601, 602, 603), '稳态满槽／批量'),
    'steady_single': ('memsteady.elf', False, (600, 601, 602, 603), '稳态满槽／单页'),
    'solo': ('membsolo.elf', True, (300, 301), '目标进程独跑'),
    'mixed': ('membmix.elf', True, (300, 301, 400, 401, 402), '目标进程与扫描混跑'),
}
METRICS = ('tick', 'faults', 'read_req', 'read_bytes', 'prefetched', 'useful', 'wasted',
           'groups', 'already_mapped', 'insufficient_slots', 'block_unavailable')
MARK = re.compile(r'^\[memobserve\] tag=(\d+) pid=(\d+) ' +
                  ' '.join(fr'{key}=(\d+)' for key in METRICS) + r'\r?$', re.MULTILINE)
RESULT = re.compile(r'^\[memobserve\] result=(-?\d+)\r?$', re.MULTILINE)


def parse(case, output):
    expected = set(CASES[case][2])
    records = MARK.findall(output)
    if RESULT.findall(output) != ['37']:
        raise ValueError('数据校验未通过或未正常退出')
    if len(records) != len(expected) or {int(row[0]) for row in records} != expected:
        raise ValueError('内存观测阶段缺失、重复或格式错误')
    marks = {int(tag): dict(pid=int(pid), **dict(zip(METRICS, map(int, values))))
             for tag, pid, *values in records}
    for mark in marks.values():
        if (mark['pid'] <= 0 or mark['useful'] + mark['wasted'] > mark['prefetched']
                or mark['read_bytes'] < 4096 * mark['read_req']):
            raise ValueError('进程、交换读取或邻页统计不一致')

    def phase(name, first, last, touches):
        a, b = marks[first], marks[last]
        diff = {key: b[key] - a[key] for key in METRICS}
        if a['pid'] != b['pid'] or min(diff.values()) < 0 or not diff['tick']:
            raise ValueError(f'阶段 {name} 的进程、时钟或增量计数不一致')
        return dict(phase=name, pid=b['pid'], touches=touches, **diff,
                    elapsed_us=f"{diff['tick'] / 10:.1f}",
                    pending_at_end=b['prefetched'] - b['useful'] - b['wasted'])

    if case == 'hot':
        rows = [phase('hot_before', 100, 101, 8), phase('cold_scan', 101, 102, 128),
                phase('hot_after', 102, 103, 8)]
        if rows[1]['faults'] == 0:
            raise ValueError('冷扫描没有触发数据缺页')
        return rows
    if case.startswith(('adj_', 'skip_')):
        rows = [phase('measure', 200, 201, 32), phase('drain', 201, 202, 64)]
        if case.endswith('_single') and marks[202]['prefetched']:
            raise ValueError('单页对照仍然发生了批量预读')
        return rows
    if case.startswith('transition_'):
        rows = [phase('prefix', 500, 501, 21), phase('jump', 501, 502, 48),
                phase('reuse', 502, 503, 128)]
        if case.endswith('_single') and marks[503]['prefetched']:
            raise ValueError('阶段切换的单页对照发生了预读')
        for row in rows:
            if row['read_bytes'] != 4096 * (row['read_req'] + row['prefetched']):
                raise ValueError('阶段读取字节数与读请求和附带页数不符')
        return rows
    if case.startswith('steady_'):
        rows = [phase('steady_scan', 600, 601, 96), phase('steady_mix', 602, 603, 80)]
        if case.endswith('_single') and marks[603]['prefetched']:
            raise ValueError('稳态满槽的单页对照发生了预读')
        for row in rows:
            if row['read_bytes'] != 4096 * (row['read_req'] + row['prefetched']):
                raise ValueError('稳态阶段读取字节数与读请求和附带页数不符')
        return rows
    rows = [phase('victim', 300, 301, 512)]
    if case == 'mixed':
        a, b, c, d, e = (marks[k] for k in (300, 301, 400, 401, 402))
        if (a['pid'] == c['pid'] or c['pid'] != d['pid'] or d['pid'] != e['pid']
                or not (c['tick'] < d['tick'] < e['tick'] and a['tick'] < d['tick'] < b['tick'])):
            raise ValueError('扫描进程中点不在目标进程的观测窗口内')
        rows.append(phase('scanner', 400, 402, 512))
        if not rows[1]['faults']:
            raise ValueError('混跑扫描进程没有触发缺页')
    return rows


FIELDS = ('round', 'case', 'phase', 'pid', 'touches', *METRICS,
          'elapsed_us', 'pending_at_end')
PHASE = {
    'hot_before': '扫描前访问热区', 'cold_scan': '连续扫描冷区',
    'hot_after': '扫描后重访热区', 'measure': '32 次访问测量窗口',
    'drain': '后续驱逐（不计入 A/B 耗时）', 'victim': '目标进程',
    'scanner': '扫描进程', 'prefix': '连续扫描', 'jump': '跳到远区', 'reuse': '八页热集重访',
    'steady_scan': '稳态纯顺扫', 'steady_mix': '稳态顺扫+热集',
}


def print_row(row):
    fb = row['already_mapped'] + row['insufficient_slots'] + row['block_unavailable']
    extra = (f"；成组 {row['groups']} 次，回退 {fb} 次"
             f"(槽不足={row['insufficient_slots']},已映射={row['already_mapped']},块不可用={row['block_unavailable']})"
             if row['groups'] or fb else '')
    print(f"    {PHASE[row['phase']]} PID {row['pid']}：{row['touches']} 次页访问，"
          f"{row['faults']} 次缺页，交换读取 {row['read_req']} 请求／{row['read_bytes']} 字节，"
          f"历时 {row['elapsed_us']} μs；邻页装入／使用／未用淘汰增量 "
          f"{row['prefetched']}/{row['useful']}/{row['wasted']}，"
          f"结束时仍待判定 {row['pending_at_end']} 页{extra}", flush=True)


def show_pairs(results):
    for key, title in [('adj', '相邻访问'), ('skip', '跳过邻页')]:
        bat, drain = results[f'{key}_batch']
        one = results[f'{key}_single'][0]
        print(f"  {title}：批量相对单页，读取请求差 {bat['read_req'] - one['read_req']:+}，"
              f"读取字节差 {bat['read_bytes'] - one['read_bytes']:+}；"
              f"测量和驱逐合计使用／未用淘汰 "
              f"{bat['useful'] + drain['useful']}/{bat['wasted'] + drain['wasted']} 页。", flush=True)
        if not bat['prefetched']:
            print('    本轮批量未触发，不能用这一轮判断预读收益。', flush=True)
    print('  阶段切换对照（4 KiB 单页 → 允许 64 KiB 成组换入）')
    for one, bat in zip(results['transition_single'], results['transition_batch']):
        print(f"    {PHASE[one['phase']]}：交换读请求 {one['read_req']} → {bat['read_req']}，"
              f"读取字节 {one['read_bytes']} → {bat['read_bytes']}；"
              f"批量邻页使用 {bat['useful']}、未用淘汰 {bat['wasted']}、"
              f"期末待判定 {bat['pending_at_end']}。")
    print('  稳态满槽对照（4 KiB 单页 → 允许成组换入）')
    for one, bat in zip(results['steady_single'], results['steady_batch']):
        print(f"    {PHASE[one['phase']]}：缺页 {one['faults']} → {bat['faults']}，"
              f"交换读请求 {one['read_req']} → {bat['read_req']}，"
              f"读取字节 {one['read_bytes']} → {bat['read_bytes']}，"
              f"用时 {one['elapsed_us']} → {bat['elapsed_us']} μs；"
              f"成组 {bat['groups']} 次，槽不足回退 {bat['insufficient_slots']} 次。")
    solo = results['solo'][0]
    mix = results['mixed'][0]
    print(f"  混跑相对独跑，目标进程缺页差 {mix['faults'] - solo['faults']:+}，"
          f"用时差 {(mix['tick'] - solo['tick']) / 10:+.1f} μs。", flush=True)


def report_transition(path, samples):
    """同一指标的三阶段、两策略共享刻度，保留中位数与范围。"""
    metrics = [('read_req', '交换读请求'), ('read_bytes', '读取字节'),
               ('useful', '首次使用的邻页'), ('wasted', '未用即淘汰'),
               ('pending_at_end', '期末待判定')]
    print('\n阶段切换跨轮汇总 · 中位数 [最小, 最大]')
    print('  每行从左到右：纯 4 KiB → 允许 64 KiB 成组换入')
    with path.open('x', encoding='utf-8') as report:
        report.write('<!doctype html><meta charset="utf-8"><html lang="zh-CN">'
                     '<title>换入策略阶段对照</title><style>body{font:16px sans-serif;'
                     'max-width:68em;margin:2em auto}td,th{padding:.4em;text-align:left}'
                     'meter{width:7em}table{border-collapse:collapse}tr{border-bottom:1px solid #ddd}'
                     '</style><h1>同一进程的换入策略对照</h1>'
                     '<p>数值为跨轮中位数 [最小, 最大]。每项指标独立定标。</p>')
        for key, label in metrics:
            limit = max(1, max(row[key] for rows in samples.values() for row in rows))
            report.write(f'<h2>{label}</h2><table><tr><th>阶段</th><th>纯 4 KiB</th>'
                         '<th>允许 64 KiB 成组换入</th></tr>')
            print(f'  {label}')
            for phase in ('prefix', 'jump', 'reuse'):
                report.write(f'<tr><th>{PHASE[phase]}</th>')
                cells = []
                for mode in ('single', 'batch'):
                    values = [row[key] for row in samples[mode] if row['phase'] == phase]
                    mid = median(values)
                    value = f'{mid:g} [{min(values)}, {max(values)}]'
                    cells.append(value)
                    report.write(f'<td><meter min="0" max="{limit}" value="{mid}"></meter> '
                                 f'{value}</td>')
                print(f'    {PHASE[phase]}：{cells[0]} → {cells[1]}')
                report.write('</tr>')
            report.write('</table>')
        report.write('</html>')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--qemu', default='qemu-system-riscv64')
    p.add_argument('--kernel', type=Path, default=Path('build/kernel.elf'))
    p.add_argument('--repeat', type=int, default=5)
    p.add_argument('--csv', type=Path)
    args = p.parse_args()
    kernel = args.kernel.resolve()
    if args.repeat < 1:
        p.error('--repeat 必须大于 0')
    if not kernel.is_file() or not kernel.with_name('boot.tar').is_file():
        p.error('找不到 kernel.elf 或 boot.tar，请先运行 make')
    stamp = datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
    output = args.csv or kernel.parent / f'mem-strategies-{stamp}.csv'
    elapsed = {case: [] for case in CASES}
    samples = {'single': [], 'batch': []}
    opened = False
    try:
        with output.open('x', encoding='utf-8-sig', newline='') as f:
            opened = True
            writer = csv.DictWriter(f, fieldnames=FIELDS)
            writer.writeheader()
            f.flush()
            print(f'内存策略逐轮数据：{output}', flush=True)
            for trial in range(1, args.repeat + 1):
                results = {}
                order = CASES if trial % 2 else reversed(CASES)
                for case in order:
                    elf, enabled, _, title = CASES[case]
                    command = 'memobserve' if enabled else 'memobserve-single'
                    print(f'\n[进行中] 策略第 {trial}/{args.repeat} 轮 · {title}', flush=True)
                    rows = run_command(args.qemu, kernel, f'{command} {elf}',
                                       lambda out: parse(case, out), timeout=60)
                    writer.writerows(dict(round=trial, case=case, **row) for row in rows)
                    f.flush()
                    for row in rows:
                        print_row(row)
                    print(f'[通过] 策略第 {trial} 轮 · {title}', flush=True)
                    results[case] = rows
                    if case.startswith('transition_'):
                        samples[case.split('_')[1]].extend(rows)
                        elapsed[case].append(sum(row['tick'] for row in rows))
                    elif case.startswith('steady_'):
                        elapsed[case].append(sum(row['tick'] for row in rows))
                    else:
                        elapsed[case].append(next(row['tick'] for row in rows
                                                  if row['phase'] in ('cold_scan', 'measure', 'victim')))
                show_pairs(results)
        chart = output.with_name(output.stem + '-phases.html')
        report_transition(chart, samples)
        print(f'阶段切换对照图：{chart}', flush=True)
    except (OSError, RuntimeError) as exc:
        print(f'[失败] {exc}', flush=True)
        if opened:
            print(f'已完成用例的数据仍保存在：{output}', flush=True)
        return 1

    print('\n策略跨轮中位数（阶段切换为三段合计；冷热仅冷扫；预读仅测量；混跑仅目标进程）：')
    for case, times in elapsed.items():
        print(f'  {CASES[case][3]}：{median(times) / 10:.1f} μs')
    print('用时是来宾墙钟，含观测边界开销和调度等待；不是单次缺页服务时间。')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
