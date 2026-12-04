"""在 QEMU 里跑换页工作负载，解析 [paging] 计数并写出 CSV。

用法：python3 tests/bench.py --kernel build/kernel.elf --repeat 3
输出：build/bench.csv（重复次数 × 程序 × 计数）以及标准输出表格。
"""
import argparse
import csv
import os
import queue
import re
import subprocess
import tempfile
import threading
import time
from pathlib import Path

PAGING = re.compile(
    r'\[paging\] faults=(\d+) page_ins=(\d+) dirty_outs=(\d+) '
    r'swap_reads=(\d+) swap_writes=(\d+) evictions=(\d+)')
RESULT = re.compile(r'\[run\] result=(-?\d+)')
FIELDS = ('faults', 'page_ins', 'dirty_outs', 'swap_reads', 'swap_writes', 'evictions')


class Machine:
    def __init__(self, qemu, kernel, data_disk):
        boot = Path(kernel).resolve().with_name('boot.tar')
        if not boot.is_file():
            raise SystemExit('missing %s; run make first' % boot)
        command = [qemu, '-machine', 'virt', '-m', '128M', '-smp', '1',
                   '-bios', 'none', '-kernel', str(Path(kernel).resolve()),
                   '-display', 'none', '-serial', 'stdio', '-monitor', 'none', '-no-reboot',
                   '-global', 'virtio-mmio.force-legacy=false',
                   '-drive', 'if=none,format=raw,readonly=on,id=bootvol,file=%s' % boot,
                   '-device', 'virtio-blk-device,drive=bootvol',
                   '-drive', 'if=none,id=eastdata,file=%s,format=raw,cache=writethrough' % data_disk,
                   '-device', 'virtio-blk-device,drive=eastdata']
        self.proc = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT, bufsize=0)
        self.queue = queue.Queue()
        self.output = bytearray()
        self.cursor = 0
        self.thread = threading.Thread(target=self._read, daemon=True)
        self.thread.start()

    def _read(self):
        while True:
            chunk = os.read(self.proc.stdout.fileno(), 1024)
            if not chunk:
                self.queue.put(None)
                return
            self.queue.put(chunk)

    def expect(self, marker, seconds=60):
        target = marker.encode()
        deadline = time.monotonic() + seconds
        while True:
            pos = self.output.find(target, self.cursor)
            if pos >= 0:
                self.cursor = pos + len(target)
                return
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AssertionError('timeout waiting for %r\n%s' % (marker, self.dump()))
            try:
                chunk = self.queue.get(timeout=remaining)
            except queue.Empty:
                raise AssertionError('timeout waiting for %r' % marker)
            if chunk is None:
                raise AssertionError('QEMU exited before %r\n%s' % (marker, self.dump()))
            self.output.extend(chunk)

    def send(self, line):
        for byte in line.encode() + b'\n':
            self.proc.stdin.write(bytes([byte]))
            self.proc.stdin.flush()
            time.sleep(0.02)

    def dump(self):
        return self.output.decode('utf-8', 'replace')

    def close(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        self.thread.join(timeout=2)
        self.proc.stdin.close()
        self.proc.stdout.close()


def run_program(machine, program):
    start = len(machine.output)
    machine.send('run ' + program)
    begin = time.monotonic()
    machine.expect('[run] result=', 90)
    machine.expect('eastos> ', 30)
    elapsed = (time.monotonic() - begin) * 1000.0
    segment = machine.output[start:machine.cursor].decode('utf-8', 'replace')
    result = RESULT.search(segment)
    paging = PAGING.search(segment)
    if not result or not paging:
        raise AssertionError('missing counters for %s\n%s' % (program, segment))
    row = {'program': program, 'result': int(result.group(1)), 'ms': int(elapsed)}
    for name, value in zip(FIELDS, paging.groups()):
        row[name] = int(value)
    return row


def one_boot(qemu, kernel, programs):
    with tempfile.TemporaryDirectory() as tmp:
        disk = Path(tmp) / 'data.img'
        with disk.open('wb') as image:
            image.truncate(4 * 1024 * 1024)
        machine = Machine(qemu, kernel, disk)
        try:
            machine.expect('eastos> ', 30)
            rows = [run_program(machine, program) for program in programs]
            machine.send('halt')
            machine.expect('[power] shutdown', 15)
            machine.proc.wait(timeout=10)
        finally:
            machine.close()
    return rows


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    parser.add_argument('--kernel', default='build/kernel.elf')
    parser.add_argument('--repeat', type=int, default=3)
    parser.add_argument('--programs', default='memory.elf,memstress.elf')
    args = parser.parse_args()

    programs = [p.strip() for p in args.programs.split(',') if p.strip()]
    rows = []
    for repeat in range(1, args.repeat + 1):
        for row in one_boot(args.qemu, args.kernel, programs):
            row['repeat'] = repeat
            rows.append(row)
            print('run %d %-14s result=%2d %s %6d ms' % (
                repeat, row['program'], row['result'],
                ' '.join('%s=%d' % (name, row[name]) for name in FIELDS), row['ms']))

    out = Path(args.kernel).resolve().parent / 'bench.csv'
    with out.open('w', newline='') as stream:
        writer = csv.DictWriter(stream, fieldnames=('repeat', 'program', 'result', 'ms') + FIELDS)
        writer.writeheader()
        writer.writerows(rows)
    print('wrote %s' % out)


if __name__ == '__main__':
    main()
