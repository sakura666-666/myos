"""Alternate two kernels on the same boot archive and fresh data disks."""
import argparse
import csv
import hashlib
from pathlib import Path
import re
from statistics import median
from qemu_session import run_command


def parse(output):
    if output.splitlines().count('[run] result=37') != 1:
        raise ValueError(output)
    late = [int(n) for n in re.findall(r'^@L (\d+)\r?$', output, re.M)]
    work = [int(n) for n in re.findall(r'^@W (\d+)\r?$', output, re.M)]
    if len(late) != 20 or len(work) != 4 or min(work) <= 4:
        raise ValueError(output)
    return late, work


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--rr', type=Path, required=True)
    p.add_argument('--candidate', type=Path, required=True)
    p.add_argument('--qemu', default='qemu-system-riscv64')
    p.add_argument('--rounds', type=int, default=6)
    p.add_argument('--csv', type=Path, required=True)
    a = p.parse_args()
    kernels = {'rr': a.rr, 'candidate': a.candidate}
    if a.rounds < 1 or a.rr.read_bytes() == a.candidate.read_bytes():
        p.error('需要两个不同的内核和至少一轮测量')
    if a.rr.with_name('boot.tar').read_bytes() != a.candidate.with_name('boot.tar').read_bytes():
        p.error('两个内核必须使用相同的启动归档')
    with a.csv.open('x',newline='') as stream:
        w = csv.writer(stream)
        w.writerow(['round','variant','kernel_sha256','median_late_ms','max_late_ms',
                    'total_chunks','min_worker_chunks',*[f'late_ticks_{i}' for i in range(20)],
                    *[f'worker_chunks_{i}' for i in range(4)]])
        for trial in range(1,a.rounds+1):
            for label in (('rr','candidate') if trial%2 else ('candidate','rr')):
                kernel = kernels[label]
                late, work = run_command(a.qemu,kernel,'run wakeprobe.elf',parse)
                summary = [median(late)/10000,max(late)/10000,sum(work),min(work)]
                w.writerow([trial,label,hashlib.sha256(kernel.read_bytes()).hexdigest(),*summary,*late,*work])
                stream.flush()
                print(trial,label,*summary,flush=True)


if __name__ == '__main__':
    main()
