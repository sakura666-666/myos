"""Isolate the guard-page and resource-exhaustion guest from boot.tar."""
import argparse
from pathlib import Path
from shutil import copyfile
import tarfile
from tempfile import TemporaryDirectory

from qemu_session import run_command


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--qemu', required=True)
    parser.add_argument('--kernel', type=Path, required=True)
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        kernel = Path(tmp) / 'kernel.elf'
        copyfile(args.kernel, kernel)
        boot = kernel.with_name('boot.tar')
        copyfile(args.kernel.with_name('boot.tar'), boot)
        with tarfile.open(boot, 'a', format=tarfile.USTAR_FORMAT) as archive:
            archive.add(args.kernel.with_name('limits.elf'), arcname='limits.elf')
        for harts in (1, 2):
            output = run_command(args.qemu, kernel, 'run limits.elf', str, harts=harts)
            if '[limits] done' not in output or '[run] result=37' not in output:
                raise RuntimeError(output)
            print(f'PASS limits harts={harts}')


if __name__ == '__main__':
    main()
