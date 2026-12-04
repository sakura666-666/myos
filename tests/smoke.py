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

class Report:
    def __init__(self):
        self.sections = [[], [], []]
        self.metrics = []
        self.logs = []
        self.active = None

    def start(self, section, boot, label):
        self.finish()
        self.active = (section, boot, label)

    def finish(self, error=None):
        if self.active is not None:
            section, boot, label = self.active
            self.sections[section].append((boot, label, error))
            self.active = None

    def show(self):
        headings = ('一、启动冒烟测试', '二、功能正确性测试', '三、边界、异常与回归测试')
        for heading, cases in zip(headings, self.sections):
            print(f'\n{heading}')
            if not cases:
                print('  [未执行]')
            for boot, label, error in cases:
                mark = '通过' if error is None else '失败'
                cycle = f'第 {boot} 轮' if boot else '独立冒烟'
                print(f'  [{mark}] {cycle}：{label}')
                if error is not None:
                    print(f'         {error}')
        print('\n四、性能基准测试')
        print('  配置：QEMU virt，单核，128 MiB RAM；以下仅为当前版本回归计数。')
        if not self.metrics:
            print('  [未采集] 尚无通过校验的换页计数。')
        for boot, program, counts in self.metrics:
            print(f'  第 {boot} 轮 {program}：缺页 {counts["faults"]} 次，'
                  f'换入 {counts["page_ins"]} 页，脏页写回 {counts["dirty_outs"]} 页，'
                  f'换页磁盘请求 {counts["swap_requests"]} 次，'
                  f'成组换入 {counts["groups"]} 次，回退 {counts["group_fallbacks"]} 次')
        print('  [未比较] 本次没有运行 main 基线，也未计时；不能据此判断提速。')
        for boot, title, log in self.logs:
            cycle = f'第 {boot} 轮' if boot else '独立冒烟'
            print(f'\n--- {cycle} QEMU {title} ---')
            print(log.rstrip() or '（无输出）')


def check_paging(program, output):
    line = re.search(r'\[paging\] ([^\r\n]+)', output)
    if not line:
        raise AssertionError(f'{program}: 没有找到换页计数')
    counts = {key: int(value) for key, value in re.findall(r'(\w+)=(\d+)', line[1])}
    reasons = ('already_mapped', 'insufficient_slots', 'block_unavailable', 'group_read_errors')
    reads, writes, groups = (counts[key] for key in ('page_ins', 'dirty_outs', 'groups'))
    # 两个工作负载都必须实际换页、写回并触发成组换入。
    if min(counts['faults'], counts['table_switches'], writes, groups) < 1 or reads < 16 * groups:
        raise AssertionError(f'{program}: 预期发生换页、写回和成组换入，实际计数：{counts}')
    # 每次成功的 16 页合并读节省 15 个请求；健康测试盘不应报告读失败。
    if counts['group_read_errors'] or counts['swap_requests'] != reads + writes - 15 * groups:
        raise AssertionError(f'{program}: 换页请求数或成组读错误数不符合预期，实际计数：{counts}')
    if counts['group_fallbacks'] != sum(counts[key] for key in reasons):
        raise AssertionError(f'{program}: 各回退原因合计不等于回退总数，实际计数：{counts}')


    return counts


def run_boot(args, data_disk, expected_counter, report, *, smoke_only=False):
    def step(section, label):
        report.start(section, 0 if smoke_only else expected_counter, label)

    step(0, 'QEMU 启动成功并进入 EastOS 控制台')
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
                raise AssertionError('预期串口输出未在规定时间出现：' + marker)
            try:
                chunk = stream.get(timeout=remaining)
            except queue.Empty:
                raise AssertionError('预期串口输出未在规定时间出现：' + marker)
            if chunk is None:
                raise AssertionError('QEMU 提前退出；预期串口输出：' + marker)
            output.extend(chunk)
    def send(command):
        # 轮询串口按人工输入节奏发送，避免宿主平台 stdio 后端突发输入丢字节。
        for byte in command.encode() + b'\n':
            proc.stdin.write(bytes([byte]))
            proc.stdin.flush()
            time.sleep(0.02)
    def shutdown():
        send('halt')
        expect('[power] shutdown')
        result = proc.wait(timeout=10)
        if result != 0:
            raise AssertionError(f'预期 QEMU 退出码为 0，实际为 {result}')

    boot = 0 if smoke_only else expected_counter
    try:
        if smoke_only:
            expect('eastos> ')
            step(0, '执行 info，核对内核特性并返回控制台')
            send('info')
            expect('paging=Sv39; user=ELF; scheduler=round-robin; replacement=Clock; filesystem=disk')
            expect('eastos> ')
            step(0, '执行 halt，核对关机标记与 QEMU 退出码 0')
            shutdown()
            report.finish()
            if args.verbose:
                report.logs.append((boot, '串口日志', output.decode(errors='replace')))
            return
        expect('[vm] Sv39 alias test passed')
        expect('hello EastOS')
        expect('[sched] PASS: timer, round robin, private stacks, yield, exit')
        expect('[user] PASS: read-only fault, write, exit, page reclaim')
        expect('[test] PASS: 64 KiB blocks, packing, reuse')
        expect('[test] PASS: pages, zero-fill, reuse, memory/string helpers')
        expect('eastos> ')
        step(1, '从磁盘装载 ELF，核对输出和退出码')
        send('run diskhello.elf')
        expect('hello from ELF')
        expect('[run] result=7')
        expect('eastos> ')
        for program in ('memory.elf', 'memseq.elf'):
            step(1, f'{program} 返回预期值 37，换页和成组 I/O 计数一致')
            start = len(output)
            send(f'run {program}')
            expect('[run] result=37')
            counts = check_paging(program, output[start:cursor].decode('ascii', errors='replace'))
            expect('eastos> ')
            report.metrics.append((expected_counter, program, counts))
        step(2 if expected_counter == 2 else 1, '重启后从同一数据盘读回计数（预期 2）' if expected_counter == 2
             else '首次使用临时数据盘建立计数（预期 1）')
        send('run counter.elf')
        expect(f'[run] result={expected_counter}')
        expect('eastos> ')
        step(1, 'Shell 能列出文件、启动 ELF 并返回控制台')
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
        step(1, '控制台的 hello、info 和内核自检都能正常运行')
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
        step(2, '截断的 ELF 返回 -22，控制台仍可用')
        send('run short.elf')
        expect('[run] result=-22')
        expect('eastos> ')
        step(2, '不存在的 ELF 返回 -2，控制台仍可用')
        send('run missing.elf')
        expect('[run] result=-2')
        expect('eastos> ')
        step(2, '触发断点异常后返回控制台')
        send('trap')
        expect('[trap] breakpoint recovered')
        expect('[trap] returned to monitor')
        expect('eastos> ')
        step(2, '异常与持久化检查后仍能正常关机')
        shutdown()
        report.finish()
        if args.verbose:
            report.logs.append((boot, '串口日志', output.decode(errors='replace')))
    except Exception:
        tail = output.decode(errors='replace').splitlines()[-40:]
        report.logs.append((boot, '串口日志（最后 40 行）', '\n'.join(tail)))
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


def main():
    parser = argparse.ArgumentParser(description='在 QEMU 中回归测试 EastOS')
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    parser.add_argument('--kernel', default='build/kernel.elf')
    parser.add_argument('--verbose', action='store_true', help='通过时也显示 QEMU 串口日志')
    args = parser.parse_args()
    report = Report()
    try:
        report.start(0, 0, '准备内核和临时数据盘')
        if not Path(args.kernel).is_file():
            raise FileNotFoundError('找不到内核 ELF，请先在项目目录编译。')
        with tempfile.TemporaryDirectory() as directory:
            smoke_disk = Path(directory) / 'smoke-data.img'
            data_disk = Path(directory) / 'regression-data.img'
            for image in (smoke_disk, data_disk):
                with image.open('wb') as f:
                    f.truncate(16 * 1024 * 1024)
            run_boot(args, smoke_disk, 0, report, smoke_only=True)
            run_boot(args, data_disk, 1, report)
            run_boot(args, data_disk, 2, report)
    except Exception as error:
        report.finish(str(error))
        report.show()
        print('\n测试结果：失败。后续未到达的检查没有计为通过。')
        return 1
    report.show()
    print('\n测试结果：独立冒烟通过，两轮 QEMU 功能与回归测试通过。')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
