#!/bin/sh
# 仅检查，不安装、不升级、不修改你的课程环境。
set -eu
printf '\n== system ==\n'
uname -m
. /etc/os-release
printf '%s\n' "$PRETTY_NAME"
printf '\n== cross compilers ==\n'
found=0
for p in riscv64-unknown-elf- riscv64-linux-gnu- riscv64-unknown-linux-gnu-; do
    if command -v "${p}gcc" >/dev/null 2>&1; then
        "${p}gcc" --version | head -n 1
        found=1
    fi
done
[ "$found" -eq 1 ] || { echo 'MISSING: RISC-V compiler'; exit 1; }
printf '\n== runtime tools ==\n'
qemu-system-riscv64 --version | head -n 1
make --version | head -n 1
python3 --version
if command -v gdb-multiarch >/dev/null 2>&1; then
    gdb-multiarch --version | head -n 1
else
    echo 'OPTIONAL MISSING: gdb-multiarch (only needed for debugging)'
fi
echo 'Environment check passed. Next: make test'
