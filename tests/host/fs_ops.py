"""文件系统 ABI 自测：多级目录、改名/跨目录移动、删除、seek 空洞、句柄语义、满盘回收。

覆盖第二步要求：
1. 多级目录创建/列举、改名与跨目录移动、错误码（EEXIST/ENOENT/ENOTDIR/EISDIR/ENOTEMPTY/EINVAL）；
2. 两个独立句柄偏移互不影响；
3. 打开中的文件被删除后旧句柄仍能读完，关闭后才回收；
4. seek 越过文件尾的空洞读回全 0，且不会读出被删文件的旧块；
5. 进程不 close 直接退出时内核自动关闭句柄并回收 unlink 延迟块；
6. 写满数据盘后删除文件，腾出的空间可重新写入，并在重启后校验。
"""
import argparse
import re
import tempfile
from pathlib import Path

from qemu_session import DISK_BYTES, run_commands, run_on_image

FILL_ROW = re.compile(r'\[fsfill\] blocks=(\d+) bytes=(\d+)')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    parser.add_argument('--kernel', type=Path, default=Path('build/kernel.elf'))
    parser.add_argument('--repeat', type=int, default=1, help='与其他套件共用参数；本套件固定单轮')
    args = parser.parse_args()
    kernel = args.kernel.resolve()

    def boot(commands, timeout=600):
        return run_commands(args.qemu, kernel, [(command, lambda output: output) for command in commands],
                            timeout=timeout)

    failures = []

    def check(condition, message):
        if not condition:
            failures.append(message)
            print(f'[失败] {message}', flush=True)

    # 1) 目录与文件 ABI：多级目录、列目录、改名/跨目录移动、删除、seek、追加、截断、独占。
    outputs = boot(['run fsdir.elf', 'run fsfile.elf', 'run fsseek.elf', 'run fschunk.elf'])
    directory, file_ops, seek_ops, chunk_ops = outputs
    check('[fsdir] done' in directory, 'fsdir 未跑到结尾')
    check('[fsdir] FAIL' not in directory, 'fsdir 内部断言失败')
    check('[run] result=37' in directory, 'fsdir 退出码不是 37')
    for expected in ('/a/b', '/a/b/c/f', '/a/b/c/x', '/z/c'):
        check(expected in directory.splitlines(), f'缺少目录列举行 {expected}')
    check('[fsfile] done' in file_ops, 'fsfile 未跑到结尾')
    check('[fsfile] FAIL' not in file_ops, 'fsfile 内部断言失败')
    check('[run] result=37' in file_ops, 'fsfile 退出码不是 37')
    check('[fsseek] done' in seek_ops, 'fsseek 未跑到结尾')
    check('[fsseek] FAIL' not in seek_ops, 'fsseek 内部断言失败')
    check('[run] result=37' in seek_ops, 'fsseek 退出码不是 37')
    check('[chunk] 1 MiB written in 512 B steps and verified' in chunk_ops,
          '512 B 步长写 1 MiB 失败（文件被打散或容量不足）')
    check('[run] result=37' in chunk_ops, 'fschunk 退出码不是 37')
    if not failures:
        print('[通过] 多级目录、列目录、改名/跨目录移动、删除、seek/空洞、追加/截断、独占创建、双句柄偏移、512 B 步长大文件', flush=True)

    # 2) 进程退出未 close：句柄自动关闭 + unlink 延迟回收。
    outputs = boot(['run fshold.elf', 'run fsafter.elf'])
    check('[fshold] wrote 5 MiB' in outputs[0] and '[run] result=37' in outputs[0],
          'fshold 未完成 5 MiB 写入与 unlink')
    check('[fsafter] reclaimed' in outputs[1] and '[run] result=37' in outputs[1],
          'fsafter 未能复用被回收的空间（4 MiB 写入失败）')
    print('[通过] 退出未关闭的句柄与 unlink 延迟块被自动回收', flush=True)

    # 3) 满盘 -> 删除 -> 重写 -> 重启校验（同一张 16 MiB 镜像）。
    with tempfile.TemporaryDirectory() as directory:
        disk = Path(directory) / 'data.img'
        with disk.open('xb') as handle:
            handle.truncate(DISK_BYTES)
        filled = run_on_image(args.qemu, kernel, [('run fsfill.elf', lambda text: text)],
                              disk, timeout=900)[0]
        row = FILL_ROW.search(filled)
        check(row is not None, 'fsfill 未报告写满时的字节数')
        if row:
            blocks, total = int(row[1]), int(row[2])
            check(blocks * 4096 == total, 'fsfill 字节数与块数不一致')
            check(total >= 6 * 1024 * 1024, f'写满容量偏小：{total} B')
            print(f'[数据] 写满 {blocks} 块 = {total} 字节后 unlink，再写入 3 MiB', flush=True)
        check('[fsfill] rewrote 3 MiB after unlink' in filled, '删除后未能重新写入 3 MiB')
        check('[run] result=37' in filled, 'fsfill 退出码不是 37')

        verified = run_on_image(args.qemu, kernel, [('run fsverify.elf', lambda text: text)],
                                disk, timeout=600)[0]
        check('[fsverify] bulk 3 MiB + marker verified after reboot' in verified,
              '重启后 3 MiB 数据或 marker 校验失败')
        check('[run] result=37' in verified, 'fsverify 退出码不是 37')
        print('[通过] 满盘删除后重新写入，并在重启后逐字节校验', flush=True)

    if failures:
        print(f'[失败] 共 {len(failures)} 项', flush=True)
        return 1
    print('[通过] 文件系统 ABI 自测全部通过', flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
