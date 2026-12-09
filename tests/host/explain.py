"""真实启动同一内核，核对解释模式下的冷查找、命中、失败与副作用次数。"""
import argparse
from pathlib import Path
import re

from qemu_session import run_commands


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    parser.add_argument('--kernel', type=Path, default=Path('build/kernel.elf'))
    args = parser.parse_args()

    def ordinary(output):
        if '[run] result=37' not in output or '[explain]' in output:
            raise ValueError(output)

    names = ['diskhello.elf', 'diskhello.elf', 'missing.elf', 'diskhello.elf',
             'counter.elf', 'counter.elf']
    commands = [('run sctiny.elf', ordinary)]
    commands.extend((f'explain {name}', str.strip) for name in names)
    outputs = run_commands(args.qemu, args.kernel, commands)
    pattern = (r'^\[explain\] program=(\S+) result=(-?\d+)\s+'
               r'\[archive\] lookups=(\d+) cache_hits=(\d+) headers_read=(\d+)\s+'
               r'\[elf\] sectors_read=(\d+) images_loaded=(\d+)\s*$')
    hello_sectors = None
    for output, name, status, hit in zip(outputs[1:], names, (7, 7, -2, 7, 1, 2),
                                         (0, 1, 0, 1, 0, 1)):
        match = re.search(pattern, output, re.MULTILINE)
        if not match or match[1] != name:
            raise ValueError(output)
        result, lookups, hits, headers, sectors, loaded = map(int, match.groups()[1:])
        if (result, lookups, hits, loaded) != (status, 1, hit, int(status >= 0)):
            raise ValueError(output)
        if (headers == 0) != bool(hit) or (sectors > 0) != bool(loaded):
            raise ValueError(output)
        if name == 'diskhello.elf':
            if hello_sectors is None:
                hello_sectors = sectors
            if sectors != hello_sectors or output.count('hello from ELF') != 1:
                raise ValueError(output)
        print(match[0].strip())
    print('[通过] 程序装载解释与实际返回值一致。')


if __name__ == '__main__':
    main()
