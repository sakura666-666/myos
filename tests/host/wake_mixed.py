"""同一前台 ELF、四个后台进程、轮换六种运行顺序。原始来宾时钟为 10 MHz。"""
import argparse
import csv
import hashlib
from itertools import permutations
from pathlib import Path
import re
from shutil import copyfile
import tarfile
from tempfile import TemporaryDirectory

from qemu_session import run_command
from wakeup import parse


WORKERS = {'cpu': 'wakecpu.elf', 'scan': 'wakescan.elf', 'write': 'wakewrite.elf'}


def prepare(kernel, root, mode):
    target = root / mode
    target.mkdir()
    copyfile(kernel, target / 'kernel.elf')
    worker = kernel.with_name(WORKERS[mode])
    with tarfile.open(kernel.with_name('boot.tar')) as src, tarfile.open(
            target / 'boot.tar', 'w', format=tarfile.USTAR_FORMAT) as dst:
        for member in src.getmembers():
            if member.name == 'wakecpu.elf':
                member.size = worker.stat().st_size
                with worker.open('rb') as f:
                    dst.addfile(member, f)
            else:
                dst.addfile(member, src.extractfile(member))
    return target / 'kernel.elf'


def sample(output):
    delays, work = parse(output)
    paging = re.search(r'^\[paging\] faults=(\d+).*?swap_requests=(\d+)', output, re.M)
    if not paging:
        raise ValueError('缺少换页计数')
    return delays, work, *map(int, paging.groups())


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--kernel', type=Path, required=True)
    p.add_argument('--qemu', default='qemu-system-riscv64')
    p.add_argument('--rounds', type=int, default=6)
    p.add_argument('--csv', type=Path)
    a = p.parse_args()
    if a.rounds < 1:
        p.error('轮数必须大于零')
    kernel = a.kernel.resolve()
    from datetime import datetime
    out = a.csv or kernel.with_name('wake-mixed-' + datetime.now().strftime('%Y%m%d-%H%M%S%f') + '.csv')
    digest = hashlib.sha256(kernel.read_bytes()).hexdigest()
    orders = list(permutations(WORKERS))
    with TemporaryDirectory() as tmp, out.open('x', newline='') as f:
        targets = {mode: prepare(kernel, Path(tmp), mode) for mode in WORKERS}
        writer = csv.writer(f)
        writer.writerow(['round','mode','kernel_sha256','p95_ms','max_ms','work','faults',
                         'swap_requests','payload_write_requests',*[f'late_ticks_{i}' for i in range(20)],
                         *[f'worker_{i}' for i in range(4)]])
        for i in range(a.rounds):
            for mode in orders[i % len(orders)]:
                delays, work, faults, swap = run_command(a.qemu, targets[mode], 'run wakeprobe.elf', sample)
                if mode == 'scan' and faults < 64:
                    raise ValueError('扫描工作集没有造成预期的换页压力')
                p95 = sorted(delays)[18] / 10000
                peak = max(delays) / 10000
                writer.writerow([i+1, mode, digest, p95, peak, sum(work), faults, swap,
                                 sum(work) if mode == 'write' else 0, *delays, *work])
                f.flush()
                print(i+1, mode, p95, peak, sum(work), faults, swap, flush=True)
    print(out)


if __name__ == '__main__':
    main()
