"""突发掉电（不发 halt 直接杀 QEMU）与"大文件 + 换页并发"验证。

1. 掉电：来宾写完 /keep 并 close、开始写 /torn 时宿主直接 kill QEMU；
   重启后 /keep 必须逐字节完好，且还能继续新建文件写入。
2. 并发：同一张盘上 spawn 一个反复换页的子进程，父进程同时写读 4 MiB 文件；
   正常关机重启后逐字节校验。
"""
import argparse
import os
import subprocess
import tempfile
import threading
import time
from pathlib import Path

from qemu_session import DISK_BYTES, run_commands, run_on_image


def qemu_command(qemu, kernel, disk):
    boot = kernel.with_name('boot.tar')
    return [qemu, '-machine', 'virt', '-m', '128M', '-smp', '1', '-bios', 'none',
            '-kernel', str(kernel), '-display', 'none', '-serial', 'stdio',
            '-monitor', 'none', '-no-reboot',
            '-global', 'virtio-mmio.force-legacy=false',
            '-drive', f'if=none,format=raw,readonly=on,id=bootvol,file={boot}',
            '-device', 'virtio-blk-device,drive=bootvol',
            '-drive', f'if=none,id=eastdata,file={disk},format=raw,cache=writethrough',
            '-device', 'virtio-blk-device,drive=eastdata']


def boot_and_kill(qemu, kernel, disk, command, marker, delay, timeout=180):
    """启动、发送命令、等 marker 出现后再等 delay 秒，直接 kill（不发 halt）。"""
    proc = subprocess.Popen(qemu_command(qemu, kernel, disk), stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
    output = bytearray()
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

    def wait_for(needle, limit):
        deadline = time.monotonic() + limit
        while True:
            with condition:
                if needle in output:
                    return True
                remaining = deadline - time.monotonic()
                if remaining <= 0 or closed.is_set():
                    return False
                condition.wait(min(remaining, 0.2))

    try:
        if not wait_for(b'eastos> ', 60):
            raise RuntimeError('未等到内核提示符')
        for byte in command.encode() + b'\n':
            proc.stdin.write(bytes([byte]))
            proc.stdin.flush()
            time.sleep(0.02)
        if not wait_for(marker.encode(), timeout):
            raise RuntimeError(f'未等到标记 {marker!r}')
        time.sleep(delay)
        proc.kill()
        proc.wait(timeout=10)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        proc.stdin.close()
        proc.stdout.close()
    return bytes(output).decode(errors='replace')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    parser.add_argument('--kernel', type=Path, default=Path('build/kernel.elf'))
    parser.add_argument('--repeat', type=int, default=1)
    args = parser.parse_args()
    kernel = args.kernel.resolve()
    failures = []

    def check(condition, message):
        if not condition:
            failures.append(message)
            print(f'[失败] {message}', flush=True)

    # 1) 突发掉电：不发 halt，直接 kill。
    with tempfile.TemporaryDirectory() as directory:
        disk = Path(directory) / 'power.img'
        with disk.open('xb') as handle:
            handle.truncate(DISK_BYTES)
        output = boot_and_kill(args.qemu, kernel, disk, 'run fspower.elf',
                               '[power] keep closed', delay=1.5)
        check('[power] keep closed' in output, '掉电前没有写完并关闭 /keep')
        check('[fs] mount refused' not in output, '掉电前挂载异常')

        recovered = run_on_image(args.qemu, kernel, [('run fspowercheck.elf', lambda text: text)],
                                 disk, timeout=600)[0]
        check('[powercheck] keep intact, new writes ok' in recovered,
              '掉电后 /keep 不完整或无法继续写入')
        check('[run] result=37' in recovered, '掉电恢复校验退出码不是 37')
        if '[fs] mount refused' in recovered:
            check(False, '掉电后拒绝挂载（应当能恢复）')
        if not failures:
            print('[通过] 写大文件中途 kill QEMU：已 close 的文件零损坏且可继续写入', flush=True)

    # 2) 同一张盘上大文件读写与进程换页并发，重启后校验。
    with tempfile.TemporaryDirectory() as directory:
        disk = Path(directory) / 'page.img'
        with disk.open('xb') as handle:
            handle.truncate(DISK_BYTES)
        output = run_on_image(args.qemu, kernel, [('run fspage.elf', lambda text: text)],
                              disk, timeout=900)[0]
        check('[fspage] 4 MiB written and verified while paging' in output,
              '大文件与换页并发时写入/读回校验失败')
        check('[run] result=37' in output, '并发用例退出码不是 37')
        check('[paging]' in output and 'swap_requests=' in output, '并发用例没有产生换页流量')

        checked = run_on_image(args.qemu, kernel, [('run fspagecheck.elf', lambda text: text)],
                               disk, timeout=600)[0]
        check('[pagecheck] concurrent 4 MiB verified after reboot' in checked,
              '重启后并发写入的文件校验失败')
        check('[run] result=37' in checked, '重启校验退出码不是 37')
        if not failures:
            print('[通过] 大文件读写与进程换页并发，重启后逐字节校验一致', flush=True)

    if failures:
        print(f'[失败] 共 {len(failures)} 项', flush=True)
        return 1
    print('[通过] 掉电与并发验证全部通过', flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
