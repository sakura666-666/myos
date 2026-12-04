"""用两个内核依次启动同一张临时盘，验证两个升级方向的计数持久化。"""
import argparse
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace

from smoke import DISK_BYTES, Report, run_boot


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('baseline', type=Path)
    parser.add_argument('candidate', type=Path)
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    args = parser.parse_args()
    for first, second in ((args.baseline, args.candidate), (args.candidate, args.baseline)):
        with TemporaryDirectory() as directory:
            disk = Path(directory) / 'data.img'
            with disk.open('xb') as stream:
                stream.truncate(DISK_BYTES)
            report = Report()
            for count, kernel in enumerate((first, second), start=1):
                print(f'启动 {kernel}，预期持久计数 {count}', flush=True)
                boot = SimpleNamespace(qemu=args.qemu, kernel=kernel, verbose=False)
                run_boot(boot, disk, count, report)
                report.finish()
        print(f'[通过] {first} → {second}', flush=True)


if __name__ == '__main__':
    main()
