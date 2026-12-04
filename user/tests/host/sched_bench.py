"""运行 EastOS 调度微基准，汇总 QEMU virt 的 guest 时间。"""
import argparse
import os
from pathlib import Path
import re
import selectors
from statistics import median
import subprocess
import tempfile
import time

# 与 kernel/arch/riscv/mtimer.S 中 QEMU virt 的配置一致。
TIMEBASE_HZ = 10_000_000
DISK_BYTES = 16 * 1024 * 1024
WORKERS = 4
BLOCKING_MIN_TICKS = 3 * 20 * (TIMEBASE_HZ // 1000)
MODES = ('cpu', 'blocking')
TASK = re.compile(
    r'\[schedbench-task\] pid=(\d+) turnaround_ticks=(\d+) waiting_ticks=(\d+) '
    r'response_ticks=(\d+) dispatches=(\d+)')
SUMMARY = re.compile(
    r'\[schedbench\] PASS mode=(cpu|blocking) completed=(\d+) '
    r'window_ticks=(\d+) preemptions=(\d+)')


def parse_report(text, mode):
    tasks = [tuple(map(int, data)) for data in TASK.findall(text)]
    entries = SUMMARY.findall(text)
    if len(entries) != 1 or len(tasks) != WORKERS or '[schedbench] FAIL' in text:
        raise ValueError('调度器报告不完整或自检失败。')
    measured_mode, completed, window, preemptions = entries[0]
    completed, window, preemptions = map(int, (completed, window, preemptions))
    if (measured_mode != mode or completed != WORKERS or window <= 0 or
            {row[0] for row in tasks} != set(range(1, WORKERS + 1)) or
            max(row[1] for row in tasks) != window):
        raise ValueError('进程数、PID、计时窗口或负载类型不一致。')
    for pid, turnaround, wait, response, dispatches in tasks:
        if not 0 <= response <= wait <= turnaround or dispatches < 4:
            raise ValueError(f'PID {pid}：响应、等待或调度次数不符合预期。')
        if mode == 'blocking' and turnaround - wait < BLOCKING_MIN_TICKS:
            raise ValueError(f'PID {pid}：阻塞时长不符，可能错误计入了就绪等待。')
    throughput = completed * TIMEBASE_HZ / window
    return tasks, throughput, preemptions


def run_sample(args, kernel, mode):
    boot = kernel.with_name('boot.tar')
    with tempfile.TemporaryDirectory() as directory:
        disk = Path(directory) / 'data.img'
        with disk.open('wb') as stream:
            stream.truncate(DISK_BYTES)
        command = [
            args.qemu, '-machine', 'virt', '-m', '128M', '-smp', '1',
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

        def expect(marker):
            nonlocal cursor
            deadline = time.monotonic() + 30
            while True:
                pos = output.find(marker, cursor)
                if pos >= 0:
                    cursor = pos + len(marker)
                    return pos
                remaining = deadline - time.monotonic()
                if remaining <= 0 or not poller.select(remaining):
                    raise ValueError(f'等待串口标记超时：{marker!r}')
                chunk = os.read(proc.stdout.fileno(), 4096)
                if not chunk:
                    raise ValueError(f'QEMU 提前退出，未看到 {marker!r}')
                output.extend(chunk)

        def send(line):
            for byte in line.encode() + b'\n':
                proc.stdin.write(bytes([byte]))
                proc.stdin.flush()
                time.sleep(0.02)

        try:
            with selectors.DefaultSelector() as poller:
                poller.register(proc.stdout, selectors.EVENT_READ)
                expect(b'eastos> ')
                start = cursor
                send(f'schedbench {mode}')
                end = expect(b'eastos> ')
                result = parse_report(output[start:end].decode(errors='replace'), mode)
                send('halt')
                expect(b'[power] shutdown')
                if proc.wait(timeout=10):
                    raise ValueError('QEMU 没有正常关机。')
                return result
        except (OSError, ValueError, subprocess.TimeoutExpired) as exc:
            tail = '\n'.join(output.decode(errors='replace').splitlines()[-30:])
            raise RuntimeError(f'{mode} 样本失败：{exc}\n--- QEMU 串口 ---\n{tail}') from exc
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
            proc.stdin.close()
            proc.stdout.close()


def main():
    parser = argparse.ArgumentParser(description='测量进程吞吐量、周转时间、就绪等待和响应时间')
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    parser.add_argument('--kernel', type=Path, default=Path('build/kernel.elf'))
    parser.add_argument('--repeat', type=int, default=5)
    args = parser.parse_args()
    if args.repeat < 2:
        parser.error('--repeat 必须至少为 2。')
    kernel = args.kernel.resolve()
    if not kernel.is_file() or not kernel.with_name('boot.tar').is_file():
        parser.error('找不到 kernel.elf 或 boot.tar，请先运行 make。')
    print('调度微基准（Scheduler Microbenchmark）')
    print('QEMU virt：单核、128 MiB RAM、guest 10 MHz 时间基准。每个样本独立启动。')
    print('4 个进程同批就绪；等待时间仅累计 READY，响应时间截至首次调度。')
    print('计时不含装载、串口打印和 QEMU 启动；吞吐量为成功完成数 / 批次计时窗口。', flush=True)
    series = {mode: [] for mode in MODES}
    try:
        for trial in range(1, args.repeat + 1):
            order = MODES if trial % 2 else MODES[::-1]
            for index, mode in enumerate(order, 1):
                current = (trial - 1) * len(MODES) + index
                print(f'\n[进行中 / RUN] 调度性能样本 {current}/{args.repeat * len(MODES)}：'
                      f'{mode}，第 {trial}/{args.repeat} 轮', flush=True)
                tasks, throughput, preemptions = run_sample(args, kernel, mode)
                series[mode].append((tasks, throughput))
                print(f'\n[通过 / PASS] {mode} 第 {trial} 轮：'
                      f'吞吐量 {throughput:.2f} 进程/秒，时钟抢占 {preemptions} 次')
                for pid, turnaround, wait, response, dispatches in tasks:
                    print(f'  PID {pid}：周转 {turnaround / 10000:.3f} ms，'
                          f'就绪等待 {wait / 10000:.3f} ms，'
                          f'首次响应 {response / 10000:.3f} ms，调度 {dispatches} 次', flush=True)
    except (OSError, RuntimeError) as exc:
        print(f'\n[失败 / FAIL] {exc}', flush=True)
        return 1
    for mode, rows in series.items():
        # 延迟按每轮进程均值先聚合，再按独立 QEMU 样本取中位数。
        print(f'\n{mode} 汇总（{len(rows)} 轮中位数 / Median across runs）：'
              f'吞吐量 {median(rate for _, rate in rows):.2f} 进程/秒')
        for index, label in [(1, '周转 / Turnaround'), (2, '等待 / Ready-queue Wait'),
                             (3, '响应 / Response')]:
            value = median(sum(task[index] for task in tasks) / WORKERS for tasks, _ in rows)
            print(f'  {label}：{value / 10000:.3f} ms')
    print('\n[未比较 / NO BASELINE] 数据只来自当前分支。')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
