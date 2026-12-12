"""Exercise the real guest, across reboots on disposable raw images.

新格式：数据盘上依次是超级块、inode 表（每个 inode 两个 512 B Bank）、按需分配的
4 KiB 数据块。这里直接解码盘上结构，验证“数据先落盘、元数据后发布、坏 Bank 回退”。
"""
import argparse
import shutil
import struct
import tempfile
import zlib
from pathlib import Path

from qemu_session import DISK_BYTES, run_on_image

FS_BASE = 16512          # 文件系统起点：换页区之后的第一个扇区
SECTOR = 512
SUPER_MAGIC = 0x4541535446533032
NODE_MAGIC = 0x45415354494e3033
EXTENTS = 56
SUPER = struct.Struct('<QQ7I')
NODE = struct.Struct('<QQII32sHH')
EXTENT = struct.Struct('<II')
NODE_CRC_OFFSET = 508


def geometry(raw):
    """从超级块读出 inode 表、数据区位置与块大小（当前为 4 KiB = 8 扇区）。"""
    fields = SUPER.unpack_from(raw, FS_BASE * SECTOR)
    magic, _generation, _version, blocks, inodes, inode_start, data_start, block_sectors, _crc = fields
    if magic != SUPER_MAGIC or block_sectors not in (2, 8):
        raise ValueError('找不到 EastOS 文件系统超级块')
    return inodes, inode_start, data_start, blocks, block_sectors


def node_at(raw, sector, bank):
    """解析一个 inode Bank；魔数、代数奇偶和 CRC 都通过才算有效。"""
    base = sector * SECTOR
    magic, generation, size, _flags, name, count, _reserved = NODE.unpack_from(raw, base)
    if magic != NODE_MAGIC or not generation or generation % 2 != bank or count > EXTENTS:
        return None
    crc = struct.unpack_from('<I', raw, base + NODE_CRC_OFFSET)[0]
    if crc != zlib.crc32(raw[base:base + NODE_CRC_OFFSET]) & 0xFFFFFFFF:
        return None
    extents = [EXTENT.unpack_from(raw, base + 60 + 8 * i) for i in range(count)]
    return {'sector': sector, 'generation': generation, 'size': size,
            'name': name.split(b'\0')[0], 'extents': extents}


def inode_index(raw, name):
    inodes, inode_start, _data_start, _blocks, _bs = geometry(raw)
    for index in range(inodes):
        for bank in (0, 1):
            node = node_at(raw, inode_start + index * 2 + bank, bank)
            if node and node['name'] == name:
                return index
    raise ValueError(f'找不到文件 {name!r}')


def generations(raw, name):
    """返回该文件所有有效 Bank，按 generation 升序。"""
    index = inode_index(raw, name)
    _inodes, inode_start, _data_start, _blocks, _bs = geometry(raw)
    found = [node for bank in (0, 1)
             if (node := node_at(raw, inode_start + index * 2 + bank, bank))]
    if not found:
        raise ValueError(f'{name!r} 没有有效 Bank')
    return sorted(found, key=lambda node: node['generation'])


def content_of(raw, node):
    _inodes, _inode_start, data_start, _blocks, block_sectors = geometry(raw)
    block_bytes = block_sectors * SECTOR
    out = bytearray()
    for start, count in node['extents']:
        for index in range(count):
            offset = (data_start + (start + index) * block_sectors) * SECTOR
            out += raw[offset:offset + block_bytes]
    return bytes(out[:node['size']])


def contents(disk, name):
    raw = disk.read_bytes()
    return content_of(raw, generations(raw, name)[-1])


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
        original = contents(disk, b'draft')
        assert len(original) == 1024 and original[-1] == 90
        boot(disk, (edit, 2), (pin, 0), (edit, 3))
        later = contents(disk, b'draft')
        assert [i for i in range(1024) if original[i] != later[i]] == [17,513,770]
        conflict = root / 'conflict.img'
        damaged = root / 'damaged.img'
        shutil.copyfile(disk, conflict)
        shutil.copyfile(disk, damaged)
        boot(disk, (undo, 0), (undo, 0), ('recoveras /draft /copy', 0),
             ('recoveras /draft /copy', -17), ('restore /other', -2))
        remaining = bytearray(original)
        remaining[513] = 1
        assert contents(disk, b'draft') == remaining
        sealed = bytearray(original)
        sealed[17] = sealed[770] = 1
        assert contents(disk, b'copy') == sealed
        boot(disk, ('restore /draft', 0))
        assert contents(disk, b'draft') == sealed
        boot(conflict, (edit, 4))
        unchanged = contents(conflict, b'draft')
        assert unchanged[770] == 2
        boot(conflict, (undo, -11))
        assert contents(conflict, b'draft') == unchanged
        # Corrupt the newest sealed payload while QEMU is off; live data is untouched.
        with damaged.open('r+b') as stream:
            stream.seek(97*512 + 17)
            stream.write(b'\xff')
        boot(damaged, (undo, -2), ('restore /draft', 0))
        assert contents(damaged, b'draft') == original
        with damaged.open('r+b') as stream:
            stream.seek(100*512 + 17)
            stream.write(b'\xff')
        boot(damaged, ('restore /draft', -22))
        assert contents(damaged, b'draft') == original
        # Two independent paths share the generation sequence, including after reboot.
        multi = root / 'multi.img'
        with multi.open('xb') as stream:
            stream.truncate(DISK_BYTES)
        boot(multi, (edit, 1), (pin, 0), ('recoveras /draft /other', 0),
             (edit, 2), (pin, 0), ('checkpoint /other', 0))
        boot(multi, (edit, 3), ('restore /draft', 0), ('recoveras /draft /first', 0),
             ('recoveras /other /second', 0))
        assert contents(multi, b'draft') == sealed
        assert contents(multi, b'first') == sealed
        assert contents(multi, b'second') == original
        boot(multi, ('checkpoint /other', 0))
        boot(multi, ('restore /draft', -2), ('restore /other', 0))

        # Boot must preserve a user-owned /worker and tolerate its damaged inode.
        worker_disk = root / 'worker.img'
        with worker_disk.open('xb') as stream:
            stream.truncate(DISK_BYTES)
        boot(worker_disk, (edit, 1), (pin, 0), ('recoveras /draft /worker', 0))
        boot(worker_disk, ('checkpoint /worker', 0))
        assert contents(worker_disk, b'worker') == original
        raw = worker_disk.read_bytes()
        _inodes, inode_start, _data_start, _blocks, _bs = geometry(raw)
        index = inode_index(raw, b'worker')
        damaged_banks = [inode_start + index * 2, inode_start + index * 2 + 1]
        with worker_disk.open('r+b') as stream:
            for sector in damaged_banks:
                stream.seek(sector * SECTOR)
                stream.write(b'BAD BANK' * 64)
        boot(worker_disk, ('checkpoint /worker', -22), (pin, 0))

        # Each inode keeps two generations; the older one still owns its own data blocks.
        fixture = root / 'banks.img'
        with fixture.open('xb') as stream:
            stream.truncate(DISK_BYTES)
        boot(fixture, (edit, 1), (edit, 2), (pin, 0), ('recoveras /draft /healthy', 0))
        raw = fixture.read_bytes()
        older, newer = generations(raw, b'draft')
        assert content_of(raw, older) == original
        assert content_of(raw, newer) == sealed

        def damage(image, sector, field):
            with image.open('r+b') as stream:
                where = sector * SECTOR + field
                stream.seek(where)
                value = stream.read(1)[0]
                stream.seek(where)
                stream.write(bytes([value ^ 0x80]))

        for label, sector, field, expected in (
                ('old-header', older['sector'], 0, sealed),
                ('new-header', newer['sector'], 0, original),
                ('new-extent', newer['sector'], 60, original)):
            image = root / (label + '.img')
            shutil.copyfile(fixture, image)
            damage(image, sector, field)
            boot(image, (pin, 0), ('recoveras /draft /checked', 0))
            assert contents(image, b'checked') == expected, label
        # Remount and allocate another file before damaging the active bank.
        reuse = root / 'reuse.img'
        shutil.copyfile(fixture, reuse)
        boot(reuse, ('run counter.elf', 1))
        assert content_of(reuse.read_bytes(), older) == original, 'fallback block reused'
        # Overwriting the older bank should release its private block again.
        released = root / 'released.img'
        shutil.copyfile(reuse, released)
        boot(released, (edit, 3), ('recoveras /draft /next', 0))
        assert generations(released.read_bytes(), b'next')[-1]['extents'] == older['extents']
        damage(reuse, newer['sector'], NODE_CRC_OFFSET)
        boot(reuse, (pin, 0), ('recoveras /draft /seen', 0))
        assert contents(reuse, b'seen') == original

        gap = root / 'gap.img'
        with gap.open('xb') as stream:
            stream.truncate(DISK_BYTES)
        boot(gap, ('run fsgap.elf', 37))
        for name in (b'near', b'far'):
            assert contents(gap, name) == b'AX'
            damage(gap, generations(gap.read_bytes(), name)[-1]['sector'], NODE_CRC_OFFSET)
            assert contents(gap, name) == b'A'
        boot(gap, ('run fsgap.elf', 37))
        assert contents(gap, b'near') == b'A\x00Z'
        assert contents(gap, b'far') == b'A' + bytes(4095) + b'Z'

        # A full-width path has no spare byte for a terminator on disk.
        longest = '/' + 'n' * 31
        boot(reuse, ('recoveras /draft ' + longest, 0), ('checkpoint ' + longest, 0))
        boot(reuse, ('restore ' + longest[:-1], -2), ('restore ' + longest, 0))
        assert contents(reuse, longest[1:].encode()) == original
        print('PASS: remount ownership, sparse tail after fallback, 31-byte name')

        broken = root / 'both-invalid.img'
        shutil.copyfile(fixture, broken)
        damage(broken, older['sector'], 0)
        damage(broken, newer['sector'], 60)
        saved = {}
        with broken.open('rb') as stream:
            for sector in (older['sector'], newer['sector']):
                stream.seek(sector * SECTOR)
                saved[sector] = stream.read(SECTOR)
        boot(broken, (pin, -22), ('checkpoint /healthy', 0))
        with broken.open('rb') as stream:
            for sector, expected in saved.items():
                stream.seek(sector * SECTOR)
                assert stream.read(SECTOR) == expected, sector
    print('PASS: two paths, eviction order, ordinary inode header/extent fallback and both invalid')
    print('PASS: 1024-byte selective undo, conflict atomicity, restore-as, reboot, CRC fallback')


if __name__ == '__main__':
    main()
