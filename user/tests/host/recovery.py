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
        # Two independent paths share the generation sequence, including after reboot.
        multi = root / 'multi.img'
        with multi.open('xb') as stream:
            stream.truncate(DISK_BYTES)
        boot(multi, (edit, 1), (pin, 0), ('recoveras /draft /other', 0),
             (edit, 2), (pin, 0), ('checkpoint /other', 0))
        boot(multi, (edit, 3), ('restore /draft', 0), ('recoveras /draft /first', 0),
             ('recoveras /other /second', 0))
        assert contents(multi, '/draft') == sealed
        assert contents(multi, '/first') == sealed
        assert contents(multi, '/second') == original
        boot(multi, ('checkpoint /other', 0))
        boot(multi, ('restore /draft', -2), ('restore /other', 0))

        # Boot must preserve a user-owned /worker and tolerate its damaged slot.
        worker_disk = root / 'worker.img'
        with worker_disk.open('xb') as stream:
            stream.truncate(DISK_BYTES)
        boot(worker_disk, (edit, 1), (pin, 0), ('recoveras /draft /worker', 0))
        boot(worker_disk, ('checkpoint /worker', 0))
        assert contents(worker_disk, '/worker') == original
        raw = worker_disk.read_bytes()[:96*512]
        headers = [sec for sec in range(0, 96, 3)
                   if raw[sec*512+24:sec*512+56].rstrip(b'\0') == b'/worker']
        assert headers
        first = min(headers) // 6 * 6
        with worker_disk.open('r+b') as stream:
            for sec in (first, first+3):
                stream.seek(sec*512)
                stream.write(b'BAD BANK')
        boot(worker_disk, ('checkpoint /worker', -22), (pin, 0))

        # Find the file by name; the monitor can allocate other slots before /draft.
        fixture = root / 'banks.img'
        with fixture.open('xb') as stream:
            stream.truncate(DISK_BYTES)
        boot(fixture, (edit, 1), (edit, 2), (pin, 0), ('recoveras /draft /healthy', 0))
        with fixture.open('rb') as stream:
            raw = stream.read(96 * 512)
        banks = [sec for sec in range(0, 96, 3)
                 if raw[sec*512+24:sec*512+56].rstrip(b'\0') == b'/draft']
        assert len(banks) == 2 and banks[0] // 6 == banks[1] // 6
        older, newer = sorted(banks, key=lambda sec: struct.unpack_from('<Q', raw, sec*512+8)[0])
        assert raw[(older+1)*512:(older+3)*512] == original
        assert raw[(newer+1)*512:(newer+3)*512] == sealed

        def damage(image, sector, field):
            with image.open('r+b') as stream:
                where = sector*512 + field
                stream.seek(where)
                value = stream.read(1)[0]
                stream.seek(where)
                stream.write(bytes([value ^ 0x80]))

        for label, sector, field, expected in (
                ('old-header', older, 0, sealed), ('new-header', newer, 0, original),
                ('new-payload', newer, 512 + 17, original)):
            image = root / (label + '.img')
            shutil.copyfile(fixture, image)
            damage(image, sector, field)
            boot(image, (pin, 0), ('recoveras /draft /checked', 0))
            assert contents(image, '/checked') == expected, label
        broken = root / 'both-invalid.img'
        shutil.copyfile(fixture, broken)
        damage(broken, older, 0)
        damage(broken, newer, 512 + 17)
        with broken.open('rb') as stream:
            stream.seek(min(banks)*512)
            damaged_bytes = stream.read(6*512)
        boot(broken, (pin, -22), ('checkpoint /healthy', 0))
        with broken.open('rb') as stream:
            stream.seek(min(banks)*512)
            assert stream.read(6*512) == damaged_bytes
    print('PASS: two paths, eviction order, ordinary bank header/payload fallback and both invalid')
    print('PASS: 1024-byte selective undo, conflict atomicity, restore-as, reboot, CRC fallback')


if __name__ == '__main__':
    main()
