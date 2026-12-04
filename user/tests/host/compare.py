"""Run byte-identical EastOS workloads against unchanged kernels."""
import argparse
import csv
from datetime import datetime, timezone
import hashlib
from pathlib import Path
import re
from statistics import median
import tarfile

from qemu_session import run_command

VARIANTS = ('main', 'try1', 'try2')
CASES = {
    'cmpseq.elf': {'mem_seq': (1536, 12288)},
    'cmprand.elf': {'mem_rand': (1536, 12288)},
    'cmpfs.elf': {'fs_write': (512, 524288), 'fs_read': (512, 524288)},
}
TITLE = {'mem_seq': '顺序访页', 'mem_rand': '固定乱序访页',
         'fs_write': '1 KiB 文件覆写', 'fs_read': '1 KiB 已打开文件读'}
ROW = re.compile(r'\[compare\] case=(\w+) n=(\d+) bytes=(\d+) ticks=(\d+)')
PAGING = ('faults', 'page_ins', 'dirty_outs', 'swap_requests', 'swap_reads', 'swap_writes', 'groups')


def parse(text, expected):
    lines = [s.strip() for s in text.splitlines()]
    if [line for line in lines if line.startswith('[run]')] != ['[run] result=37']:
        raise ValueError('来宾未成功通过内容校验并返回 37')
    data = {}
    for line in lines:
        if not line.startswith('[compare]'):
            continue
        parsed = ROW.fullmatch(line)
        if not parsed:
            raise ValueError(f'来宾报告不完整：{line}')
        key, n, size, elapsed = parsed.groups()
        n, size, elapsed = int(n), int(size), int(elapsed)
        if key in data or expected.get(key) != (n, size) or elapsed <= 0:
            raise ValueError(f'负载次数、字节数或时钟不符：{line}')
        data[key] = dict(samples=n, bytes=size, ticks=elapsed)
    if set(data) != set(expected):
        raise ValueError('缺少规定的负载报告')
    by_native = [line for line in lines if line.startswith('[paging] ')]
    paging = {}
    if len(by_native) == 1:
        native = dict(re.findall(r'(\w+)=(\d+)', by_native[0]))
        paging = {key: int(native[key]) for key in PAGING if key in native}
    return data, paging


def fingerprint(path):
    image = path.with_name('boot.tar')
    if not path.is_file() or not image.is_file():
        raise ValueError(f'缺少编译产物：{path} 或 {image}')
    with tarfile.open(image, 'r:') as archive:
        data = {}
        for name in CASES:
            matches = [entry for entry in archive.getmembers() if entry.name == name and entry.isfile()]
            if len(matches) != 1:
                raise ValueError(f'{image} 缺少唯一的 {name}，请用测试分支重新 make')
            with archive.extractfile(matches[0]) as stream:
                data[name] = hashlib.sha256(stream.read()).hexdigest()
    return hashlib.sha256(path.read_bytes()).hexdigest(), data


def target(value):
    label, sep, path = value.partition('=')
    if not sep or not path or label not in VARIANTS:
        raise argparse.ArgumentTypeError('--target 使用 main=路径 或 try1/try2=路径')
    return label, Path(path).resolve()


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument('--qemu', default='qemu-system-riscv64')
    args.add_argument('--repeat', type=int, default=5)
    args.add_argument('--kernel', type=Path, default=Path('build/kernel.elf'))
    args.add_argument('--variant', choices=VARIANTS)
    args.add_argument('--target', type=target, action='append', help='可重复：版本名=kernel.elf 路径')
    args.add_argument('--csv', type=Path)
    options = args.parse_args()
    if options.repeat < 1 or bool(options.variant) == bool(options.target):
        args.error('指定 --variant 或若干 --target，且 --repeat 至少为 1')
    tlist = options.target or [(options.variant, options.kernel.resolve())]
    targets = dict(tlist)
    if len(tlist) != len(targets):
        args.error('版本标签不能重复')
    try:
        identities = {name: fingerprint(path) for name, path in targets.items()}
    except (OSError, ValueError, tarfile.TarError) as exc:
        args.error(str(exc))
    reference = next(iter(identities.values()))[1]
    if any(elfs != reference for _, elfs in identities.values()):
        args.error('三组来宾 ELF 的 SHA-256 须一致。请使用同一套编译器和测试提交重编。')
    if len({digest for digest, _ in identities.values()}) != len(identities):
        args.error('不同版本指向相同内核文件；请核对分支与构建目录。')
    stamp = datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
    output = options.csv or tlist[0][1].parent / f'branch-compare-{stamp}.csv'
    history = {}
    fields = ('round', 'variant', 'metric', 'samples', 'bytes', 'ticks', 'elapsed_us',
              'elf_sha256', 'kernel_sha256', *('native_' + key for key in PAGING))
    print('单核 QEMU virt／128 MiB；各样本全新 16 MiB 数据镜像；来宾 ELF 逐字节核对。', flush=True)
    print(f'逐轮 CSV：{output}', flush=True)
    try:
        with output.open('x', encoding='utf-8-sig', newline='') as stream:
            writer = csv.DictWriter(stream, fieldnames=fields)
            writer.writeheader()
            stream.flush()
            order0 = tuple(name for name in VARIANTS if name in targets)
            for trial in range(1, options.repeat + 1):
                offset = (trial - 1) % len(order0)
                order = order0[offset:] + order0[:offset]
                loads = tuple(CASES) if trial % 2 else tuple(reversed(CASES))
                for elf in loads:
                    for name in order:
                        print(f'[进行中] {trial}/{options.repeat} · {name} · {elf}', flush=True)
                        data, counters = run_command(
                            options.qemu, targets[name], f'run {elf}',
                            lambda report: parse(report, CASES[elf]), timeout=90)
                        ksha, eshas = identities[name]
                        for key, row in data.items():
                            history.setdefault((name, key), []).append(row['ticks'])
                            native = ({f'native_{key}': value for key, value in counters.items()}
                                      if key.startswith('mem_') else {})
                            writer.writerow(dict(round=trial, variant=name, metric=key, **row,
                                                 elapsed_us=row['ticks'] / 10,
                                                 elf_sha256=eshas[elf], kernel_sha256=ksha, **native))
                            print(f'  [通过] {TITLE[key]}：{row["ticks"]/10:.1f} μs'
                                  + (f'，原生换页计数 {counters}' if native else ''), flush=True)
                        stream.flush()
    except (OSError, RuntimeError) as exc:
        print(f'[失败] {exc}；仅已完成的样本可用。', flush=True)
        return 1
    print('\n各版本四项中位数（只比较同一指标）')
    for name in order0:
        for key in TITLE:
            m = median(history[name, key])
            line = f'  {name:5s} {TITLE[key]}：{m/10:.1f} μs'
            if name != 'main' and 'main' in targets:
                base = median(history['main', key])
                change = (m / base - 1) * 100
                direction = '缩短' if change < 0 else '增加'
                precision = 3 if change < -99.9 else 1
                line += f'；用时较 main {direction} {abs(change):.{precision}f}%，速度比 {base/m:.2f}×'
            print(line)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
