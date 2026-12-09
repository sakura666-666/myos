"""挂载策略验证：空盘 / 旧格式 / 单份元数据损坏 / 两份都不可用。

关键约束：只有超级块所在的两个扇区**全零**（全新空盘）才允许自动格式化；非零但
两份超级块都校验失败时必须拒绝挂载，并且一个字节都不写盘。
"""
import argparse
import hashlib
import struct
import tempfile
import zlib
from pathlib import Path

from qemu_session import DISK_BYTES, run_on_image

FS_BASE = 16512
SECTOR = 512
SUPER = struct.Struct('<QQ7I')
SUPER_MAGIC = 0x4541535446533032
VERSION_OFFSET = 16
CRC_OFFSET = 40
GEOMETRY_OFFSET = 20


def super_bytes(raw):
    return [raw[(FS_BASE + copy) * SECTOR:(FS_BASE + copy + 1) * SECTOR] for copy in (0, 1)]


def fs_region_digest(raw):
    return hashlib.sha256(raw[FS_BASE * SECTOR:]).hexdigest()


def damage(image, copy, offset, mask=0x80):
    with image.open('r+b') as stream:
        where = (FS_BASE + copy) * SECTOR + offset
        stream.seek(where)
        value = stream.read(1)[0]
        stream.seek(where)
        stream.write(bytes([value ^ mask]))


def mark_old_version(image):
    """把两份超级块的 version 改成 2 并重算 CRC，模拟旧格式盘（不是损坏）。"""
    with image.open('r+b') as stream:
        for copy in (0, 1):
            base = (FS_BASE + copy) * SECTOR
            stream.seek(base)
            block = bytearray(stream.read(SECTOR))
            struct.pack_into('<I', block, VERSION_OFFSET, 2)
            struct.pack_into('<I', block, CRC_OFFSET, zlib.crc32(bytes(block[:CRC_OFFSET])) & 0xFFFFFFFF)
            stream.seek(base)
            stream.write(block)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--qemu', default='qemu-system-riscv64')
    parser.add_argument('--kernel', type=Path, default=Path('build/kernel.elf'))
    parser.add_argument('--repeat', type=int, default=1)
    args = parser.parse_args()
    kernel = args.kernel.resolve()

    def boot(disk, command):
        return run_on_image(args.qemu, kernel, [(command, lambda text: text)], disk, timeout=600)[0]

    failures = []

    def check(condition, message):
        if not condition:
            failures.append(message)
            print(f'[失败] {message}', flush=True)

    with tempfile.TemporaryDirectory() as directory:
        disk = Path(directory) / 'data.img'
        with disk.open('xb') as handle:
            handle.truncate(DISK_BYTES)

        # 1) 全新空盘：两个超级块扇区全零 → 允许格式化并写入数据。
        output = boot(disk, 'run fsseed.elf')
        check('[fs] formatted' in output, '空盘没有自动格式化')
        check('[seed] /data written' in output and '[run] result=37' in output, '空盘写入 /data 失败')
        raw = disk.read_bytes()
        magic = SUPER.unpack_from(raw, FS_BASE * SECTOR)[0]
        check(magic == SUPER_MAGIC, '格式化后超级块魔数不对')
        valid_super = super_bytes(raw)[1]
        print('[通过] 空盘（两个超级块扇区全零）自动格式化并写入数据', flush=True)

        # 2) 单份超级块损坏：仍应挂载成功并读到正确数据。
        damage(disk, 0, GEOMETRY_OFFSET)
        output = boot(disk, 'run fsdata.elf')
        check('[data] /data verified' in output and '[run] result=37' in output,
              '单份超级块损坏后未能读到正确数据')
        check('[fs] mount refused' not in output, '单份损坏不应拒绝挂载')
        print('[通过] 单份超级块损坏时仍能挂载并读回正确数据', flush=True)

        # 3) 两份都不可用：必须拒绝挂载，且文件系统区一个字节都不变。
        damage(disk, 1, GEOMETRY_OFFSET)
        before = fs_region_digest(disk.read_bytes())
        output = boot(disk, 'run fsdata.elf')
        after = fs_region_digest(disk.read_bytes())
        check('[fs] mount refused' in output, '两份超级块都坏时没有拒绝挂载')
        check('superblock damaged' in output, '拒绝原因未区分元数据损坏')
        check('[run] result=1' in output, '拒绝挂载后调用没有失败返回')
        check(before == after, '拒绝挂载时仍然改写了盘面')
        print('[通过] 两份超级块都不可用时拒绝挂载且不改盘', flush=True)

        # 4) 旧格式盘：把两份超级块的版本号改成 2（CRC 同步重算），属于"不支持的格式"，
        #    必须拒绝挂载而不是偷偷重新格式化。
        old = bytearray(valid_super)
        struct.pack_into('<I', old, VERSION_OFFSET, 2)
        struct.pack_into('<I', old, CRC_OFFSET, zlib.crc32(bytes(old[:CRC_OFFSET])) & 0xFFFFFFFF)
        with disk.open('r+b') as stream:
            for copy in (0, 1):
                stream.seek((FS_BASE + copy) * SECTOR)
                stream.write(old)
        before = fs_region_digest(disk.read_bytes())
        output = boot(disk, 'run fsdata.elf')
        after = fs_region_digest(disk.read_bytes())
        check('unsupported on-disk version 2' in output, '旧格式盘没有给出可区分的原因')
        check('[fs] mount refused' in output, '旧格式盘没有被拒绝')
        check(before == after, '旧格式盘被改写（不应自动迁移）')
        print('[通过] 旧格式盘（version=2）拒绝挂载、不做自动迁移', flush=True)

    if failures:
        print(f'[失败] 共 {len(failures)} 项', flush=True)
        return 1
    print('[通过] 挂载策略：空盘才格式化；损坏/旧格式一律拒绝且不写盘', flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
