"""性能用例共用的 QEMU 启动、临时磁盘和串口交互。

串口读取用后台线程 + 条件变量而不是 selectors：Windows 的 selectors 只支持套接字，
用轮询/线程两种方式在 Linux 与 Windows 上的行为完全一致（同样的超时语义、同样
的错误信息），因此同一套用例在两种宿主上都能跑。
"""
import os
from pathlib import Path
import subprocess
import tempfile
import threading
import time

DISK_BYTES = 16 * 1024 * 1024
BENCH_DISK_BYTES = 64 * 1024 * 1024
BENCH_SIGNATURE_OFFSET = 65535 * 512
BENCH_SIGNATURE = b'EASTOS-DISKBENCH-SCRATCH-V1'.ljust(512, b'\0')


def run_command(qemu, kernel, monitor_command, parse, *, timeout=30, disk_bench=False, harts=1):
    return run_commands(qemu, kernel, [(monitor_command, parse)], timeout=timeout,
                        disk_bench=disk_bench, harts=harts)[0]


def run_commands(qemu, kernel, commands, *, timeout=30, disk_bench=False, harts=1):
    """在同一次启动中依次执行命令，每条命令只解析自己的输出。"""
    with tempfile.TemporaryDirectory() as directory:
        disk = Path(directory) / 'data.img'
        with disk.open('xb') as stream:
            stream.truncate(BENCH_DISK_BYTES if disk_bench else DISK_BYTES)
            if disk_bench:
                # opt-in marker above the file system and swap, just below the test region
                stream.seek(BENCH_SIGNATURE_OFFSET)
                stream.write(BENCH_SIGNATURE)
        return run_on_image(qemu, kernel, commands, disk, timeout=timeout, harts=harts)


def run_on_image(qemu, kernel, commands, disk, *, timeout=30, harts=1):
    """Boot one session on an image owned by the calling test."""
    boot = kernel.with_name('boot.tar')
    command = [
        qemu, '-machine', 'virt', '-m', '128M', '-smp', str(harts),
        '-bios', 'none', '-kernel', str(kernel), '-display', 'none',
        '-serial', 'stdio', '-monitor', 'none', '-no-reboot',
        '-global', 'virtio-mmio.force-legacy=false',
        '-drive', f'if=none,format=raw,readonly=on,id=bootvol,file={boot}',
        '-device', 'virtio-blk-device,drive=bootvol',
        '-drive', f'if=none,id=eastdata,file={disk},format=raw,cache=writethrough',
        '-device', 'virtio-blk-device,drive=eastdata',
    ]
    proc = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, bufsize=0)
    output = bytearray()
    cursor = 0
    condition = threading.Condition()
    closed = threading.Event()

    def reader():
        try:
            while True:
                chunk = os.read(proc.stdout.fileno(), 4096)
                if not chunk:
                    break
                with condition:
                    output.extend(chunk)
                    condition.notify_all()
        finally:
            closed.set()
            with condition:
                condition.notify_all()

    threading.Thread(target=reader, daemon=True).start()

    def expect(marker):
        nonlocal cursor
        deadline = time.monotonic() + timeout
        while True:
            with condition:
                pos = output.find(marker, cursor)
                if pos >= 0:
                    cursor = pos + len(marker)
                    return pos
                remaining = deadline - time.monotonic()
                if remaining <= 0 or closed.is_set():
                    raise ValueError(f'等待串口标记超时：{marker!r}')
                condition.wait(min(remaining, 0.2))

    def send(line):
        for byte in line.encode() + b'\n':
            proc.stdin.write(bytes([byte]))
            proc.stdin.flush()
            time.sleep(0.02)

    monitor_command = 'boot'
    try:
        expect(b'eastos> ')
        results = []
        for monitor_command, parse in commands:
            start = cursor
            send(monitor_command)
            end = expect(b'eastos> ')
            results.append(parse(output[start:end].decode(errors='replace')))
        send('halt')
        expect(b'[power] shutdown')
        if proc.wait(timeout=10):
            raise ValueError('QEMU 没有正常关机。')
        return results
    except (OSError, ValueError, subprocess.TimeoutExpired) as exc:
        tail = '\n'.join(output.decode(errors='replace').splitlines()[-30:])
        raise RuntimeError(f'{monitor_command} 样本失败：{exc}\n--- QEMU 串口 ---\n{tail}') from exc
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        proc.stdin.close()
        proc.stdout.close()
