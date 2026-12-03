"""真实启动 QEMU，验证启动、内存自检、命令输入、异常恢复及正常关机。"""
import argparse
import tarfile
import tempfile
from io import BytesIO
import os
import queue
import re
import subprocess
import threading
import time
from pathlib import Path

def main(data_disk, expected_counter):
    parser = argparse.ArgumentParser()
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    parser.add_argument('--kernel', default='build/kernel.elf')
    args = parser.parse_args()
    if not Path(args.kernel).is_file():
        parser.error('kernel ELF does not exist; run make first')
    command = [args.qemu, '-machine', 'virt', '-m', '128M', '-smp', '1',
               '-bios', 'none', '-kernel', str(Path(args.kernel).resolve()),
               '-display', 'none', '-serial', 'stdio', '-monitor', 'none', '-no-reboot']
    disk = Path(args.kernel).resolve().with_name('boot.tar')
    # Keep the normal boot image intact. Add one truncated ELF to a test copy.
    temp_disk = tempfile.TemporaryDirectory()
    test_image = Path(temp_disk.name) / 'boot.tar'
    test_image.write_bytes(disk.read_bytes())
    with tarfile.open(test_image, 'a', format=tarfile.USTAR_FORMAT) as volume:
        bad = tarfile.TarInfo('short.elf')
        bad.size = 4
        volume.addfile(bad, BytesIO(bytes.fromhex('7f454c46')))
    command += ['-global', 'virtio-mmio.force-legacy=false', '-drive',
                f'if=none,format=raw,readonly=on,id=bootvol,file={test_image}',
                '-device', 'virtio-blk-device,drive=bootvol']
    command += ['-drive', f'if=none,id=eastdata,file={data_disk},format=raw,cache=writethrough',
                '-device', 'virtio-blk-device,drive=eastdata']
    proc = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, bufsize=0)
    stream = queue.Queue()
    output = bytearray()
    def read_output():
        while True:
            chunk = os.read(proc.stdout.fileno(), 1024)
            if not chunk:
                stream.put(None)
                break
            stream.put(chunk)
    thread = threading.Thread(target=read_output, daemon=True)
    thread.start()
    cursor = 0
    def expect(marker, seconds=20):
        nonlocal cursor
        target = marker.encode()
        deadline = time.monotonic() + seconds
        while True:
            pos = output.find(target, cursor)
            if pos >= 0:
                cursor = pos + len(target)
                return
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AssertionError('timeout waiting for: ' + marker)
            try:
                chunk = stream.get(timeout=remaining)
            except queue.Empty:
                raise AssertionError('timeout waiting for: ' + marker)
            if chunk is None:
                raise AssertionError('QEMU exited before: ' + marker)
            output.extend(chunk)
    def send(command):
        # 轮询串口按人工输入节奏发送，避免宿主平台 stdio 后端突发输入丢字节。
        for byte in command.encode() + b'\n':
            proc.stdin.write(bytes([byte]))
            proc.stdin.flush()
            time.sleep(0.02)
    try:
        expect('[vm] Sv39 alias test passed')
        expect('hello EastOS')
        expect('[sched] PASS: timer, round robin, private stacks, yield, exit')
        expect('[user] PASS: read-only fault, write, exit, page reclaim')
        expect('[test] PASS: 64 KiB blocks, packing, reuse')
        expect('[test] PASS: pages, zero-fill, reuse, memory/string helpers')
        expect('eastos> ')
        send('run short.elf')
        expect('[run] result=-22')
        expect('eastos> ')
        send('run missing.elf')
        expect('[run] result=-2')
        expect('eastos> ')
        send('run diskhello.elf')
        expect('hello from ELF')
        expect('[run] result=7')
        expect('eastos> ')
        send('run counter.elf')
        expect(f'[run] result={expected_counter}')
        expect('eastos> ')
        start = len(output)
        send('run memory.elf')
        expect('[run] result=37')
        paging = re.search(rb'faults=(\d+) page_ins=(\d+) dirty_outs=(\d+) swap_requests=(\d+) table_switches=(\d+) groups=(\d+) group_fallbacks=(\d+)', output[start:cursor])
        if paging is None:
            raise AssertionError('missing paging counters for memory.elf')
        faults, reads, writes, requests, switches, groups, fallbacks = map(int, paging.groups())
        # 两个顺序进程各命中一次。稀疏进程只走 4 KiB；预算不足也要继续运行。
        if (min(faults, reads, writes, switches, fallbacks) == 0 or groups != 2
                or requests != reads + writes - 15 * groups):
            raise AssertionError(f'inconsistent paging counters: {paging.group()}')
        expect('eastos> ')
        send('run memseq.elf')
        expect('[run] result=37')
        expect('eastos> ')
        send('run shell.elf')
        expect('sh> ')
        send('ls')
        expect('/counter')
        expect('sh> ')
        send('diskhello.elf')
        expect('hello from ELF')
        expect('sh> ')
        send('exit')
        expect('[run] result=0')
        expect('eastos> ')
        send('run hello')
        expect('hello EastOS')
        expect('[run] exit=0')
        expect('eastos> ')
        send('info')
        expect('paging=Sv39; user=ELF; scheduler=round-robin; replacement=Clock; filesystem=disk')
        expect('eastos> ')
        send('test')
        expect('hello EastOS')
        expect('[sched] PASS: timer, round robin, private stacks, yield, exit')
        expect('[user] PASS: read-only fault, write, exit, page reclaim')
        expect('[test] PASS: 64 KiB blocks, packing, reuse')
        expect('[test] PASS: pages, zero-fill, reuse, memory/string helpers')
        expect('eastos> ')
        send('trap')
        expect('[trap] breakpoint recovered')
        expect('[trap] returned to monitor')
        expect('eastos> ')
        send('halt')
        expect('[power] shutdown')
        result = proc.wait(timeout=10)
        assert result == 0, 'QEMU returned ' + str(result)
        print(output.decode(errors='replace'))
        print('SMOKE PASS: boot, allocator, monitor, trap return, shutdown')
    except Exception:
        print(output.decode(errors='replace'))
        raise
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
        thread.join(timeout=2)
        proc.stdin.close()
        proc.stdout.close()
        temp_disk.cleanup()
if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as directory:
        data_disk = Path(directory) / 'data.img'
        with data_disk.open('wb') as f:
            f.truncate(16 * 1024 * 1024)
        main(data_disk, 1)
        main(data_disk, 2)
        print('PERSIST PASS: counter survived a second QEMU boot')
