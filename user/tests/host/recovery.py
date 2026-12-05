"""Exercise the real guest, across reboots on disposable raw images."""
import argparse
import shutil
import struct
import tempfile
from pathlib import Path

from qemu_session import DISK_BYTES, run_on_image


def contents(disk, name):
    raw = disk.read_bytes()[:96 * 512]
    records = []
    for sector in range(0, 96, 3):
        off = sector * 512
        magic, gen, size, path = struct.unpack_from('<QQQ32s', raw, off)
        if magic == 0x4541535446533031 and path.rstrip(b'\0') == name.encode():
            records.append((gen, raw[off+512:off+512+size]))
    return max(records)[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    parser.add_argument('--kernel', type=Path, default=Path('build/kernel.elf'))
    args = parser.parse_args()
    edit = 'run revision.elf'
    pin = 'checkpoint /draft'
    undo = 'unwrite /draft'

    def boot(image, *cases):
        def check(command, expected):
            def parse(output):
                marker = f'[{command.split()[0]}] result={expected}'
                if marker not in output.splitlines():
                    raise ValueError(output)
                print(command, '->', expected, flush=True)
            return parse
        run_on_image(args.qemu, args.kernel, [(c, check(c, r)) for c, r in cases], image)

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        disk = root / 'live.img'
        with disk.open('xb') as stream:
            stream.truncate(DISK_BYTES)
        boot(disk, ('restore /draft', -2), (edit, 1), (pin, 0), (undo, -2))
        original = contents(disk, '/draft')
        assert len(original) == 1024 and original[-1] == 90
        boot(disk, (edit, 2), (pin, 0), (edit, 3))
        later = contents(disk, '/draft')
        assert [i for i in range(1024) if original[i] != later[i]] == [17,513,770]
        conflict = root / 'conflict.img'
        damaged = root / 'damaged.img'
        shutil.copyfile(disk, conflict)
        shutil.copyfile(disk, damaged)
        boot(disk, (undo, 0), (undo, 0), ('recoveras /draft /copy', 0),
             ('recoveras /draft /copy', -17), ('restore /other', -2))
        remaining = bytearray(original)
        remaining[513] = 1
        assert contents(disk, '/draft') == remaining
        sealed = bytearray(original)
        sealed[17] = sealed[770] = 1
        assert contents(disk, '/copy') == sealed
        boot(disk, ('restore /draft', 0))
        assert contents(disk, '/draft') == sealed
        boot(conflict, (edit, 4))
        unchanged = contents(conflict, '/draft')
        assert unchanged[770] == 2
        boot(conflict, (undo, -11))
        assert contents(conflict, '/draft') == unchanged
        # Corrupt the newest sealed payload while QEMU is off; live data is untouched.
        with damaged.open('r+b') as stream:
            stream.seek(97*512 + 17)
            stream.write(b'\xff')
        boot(damaged, (undo, -2), ('restore /draft', 0))
        assert contents(damaged, '/draft') == original
        with damaged.open('r+b') as stream:
            stream.seek(100*512 + 17)
            stream.write(b'\xff')
        boot(damaged, ('restore /draft', -22))
        assert contents(damaged, '/draft') == original
    print('PASS: 1024-byte selective undo, conflict atomicity, restore-as, reboot, CRC fallback')


if __name__ == '__main__':
    main()
