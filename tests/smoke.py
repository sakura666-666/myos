"""真实启动 QEMU，验证启动、内存自检、命令输入、异常恢复及正常关机。"""
import argparse
import os
import queue
import subprocess
import threading
import time
from pathlib import Path

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    parser.add_argument('--kernel', default='build/kernel.elf')
    args = parser.parse_args()
    if not Path(args.kernel).is_file():
        parser.error('kernel ELF does not exist; run make first')
    command = [args.qemu, '-machine', 'virt', '-m', '128M', '-smp', '1',
               '-bios', 'none', '-kernel', str(Path(args.kernel).resolve()),
               '-display', 'none', '-serial', 'stdio', '-monitor', 'none', '-no-reboot']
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
        expect('[user] PASS: read-only fault, write, exit, page reclaim')
        expect('[test] PASS: 64 KiB blocks, packing, reuse')
        expect('[test] PASS: pages, zero-fill, reuse, memory/string helpers')
        expect('eastos> ')
        send('info')
        expect('paging=Sv39; user=embedded; syscalls=write,exit; timer/scheduler/filesystem=TODO')
        expect('eastos> ')
        send('test')
        expect('hello EastOS')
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
if __name__ == '__main__':
    main()
