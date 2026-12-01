# 在 Ubuntu 项目根目录执行；无需 sudo。不要修改课程项目的 Makefile。
.DEFAULT_GOAL := all
.DELETE_ON_ERROR:
SHELL := /bin/sh
BUILD := build
TOOLPREFIX ?= $(shell for p in riscv64-unknown-elf- riscv64-linux-gnu- riscv64-unknown-linux-gnu-; do \
if command -v $${p}gcc >/dev/null 2>&1; then printf '%s' $$p; break; fi; done)
KCC := $(TOOLPREFIX)gcc
KOBJDUMP := $(TOOLPREFIX)objdump
QEMU ?= qemu-system-riscv64
PYTHON ?= python3
GDB ?= gdb-multiarch
GDB_PORT ?= 12345
GDB_BIND ?= 127.0.0.1
GDB_ENDPOINT = $(GDB_BIND):$(GDB_PORT)
# 可供高级验证工具显式覆盖 KCC；日常开发无需设置。
ARCH_FLAGS := -march=rv64gc -mabi=lp64 -mcmodel=medany -mno-relax
COMMON_FLAGS := $(ARCH_FLAGS) -ffreestanding -fno-builtin -fno-stack-protector \
-fno-pie -fno-pic -fno-omit-frame-pointer -fno-common -msmall-data-limit=0 \
-ffunction-sections -fdata-sections -Iinclude -g3 -O2 -MMD -MP
CFLAGS := $(COMMON_FLAGS) -std=gnu11 -Wall -Wextra -Werror
ASFLAGS := $(COMMON_FLAGS)
LINKFLAGS := $(ARCH_FLAGS) -nostdlib -static -no-pie -Wl,--build-id=none \
-Wl,--no-relax -Wl,-e,_entry -Wl,-T,arch/riscv/kernel.ld -Wl,-Map,$(BUILD)/kernel.map
SOURCES_C := $(shell find boot arch kernel drivers platform lib -name '*.c' | sort)
SOURCES_S := $(shell find boot arch user -name '*.S' | sort)
OBJECTS := $(patsubst %.c,$(BUILD)/%.o,$(SOURCES_C)) $(patsubst %.S,$(BUILD)/%.o,$(SOURCES_S))
QEMU_ARGS := -machine virt -m 128M -smp 1 -bios none -kernel $(BUILD)/kernel.elf \
-display none -serial stdio -monitor none -no-reboot

.PHONY: all check-tools run test debug gdb clean disasm help
all: $(BUILD)/kernel.elf $(BUILD)/boot.tar
	@printf "内核已就绪：%s\n" "$<"

check-tools:
	@command -v $(firstword $(KCC)) >/dev/null 2>&1 || { echo '找不到交叉编译器，请看 docs/01-快速开始.md'; exit 1; }
	@$(KCC) -dumpmachine | grep -q riscv64 || { echo '需要 RISC-V 64 位交叉编译器，不能使用本机 x86 gcc'; exit 1; }

$(BUILD)/%.o: %.c | check-tools
	@mkdir -p $(dir $@)
	@printf "  CC  %s\n" "$<"
	$(if $(filter 1,$(V)),,@)$(KCC) $(CFLAGS) -c $< -o $@
$(BUILD)/%.o: %.S | check-tools
	@mkdir -p $(dir $@)
	@printf "  AS  %s\n" "$<"
	$(if $(filter 1,$(V)),,@)$(KCC) $(ASFLAGS) -c $< -o $@
$(BUILD)/kernel.elf: $(OBJECTS) arch/riscv/kernel.ld Makefile
	@printf "  LD  %s\n" "$@"
	$(if $(filter 1,$(V)),,@)$(KCC) $(LINKFLAGS) $(OBJECTS) -o $@

$(BUILD)/diskhello.elf: apps/diskhello.S apps/user.ld
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -nostdlib -static -no-pie -Wl,--build-id=none,-T,apps/user.ld -o $@ $<

$(BUILD)/boot.tar: $(BUILD)/diskhello.elf
	tar --format=ustar -cf $@ -C $(BUILD) diskhello.elf

QEMU_ARGS += -global virtio-mmio.force-legacy=false -drive if=none,format=raw,readonly=on,id=bootvol,file=$(BUILD)/boot.tar -device virtio-blk-device,drive=bootvol

run: all
	$(QEMU) $(QEMU_ARGS)
test: all
	$(PYTHON) tests/smoke.py --qemu $(QEMU) --kernel $(BUILD)/kernel.elf
debug: all
	$(QEMU) $(QEMU_ARGS) -S -gdb tcp:$(GDB_ENDPOINT)
gdb:
	$(GDB) $(BUILD)/kernel.elf -ex 'set architecture riscv:rv64' \
	    -ex 'target remote $(GDB_ENDPOINT)' -ex 'break kernel_main'
disasm: all
	$(KOBJDUMP) -S $(BUILD)/kernel.elf > $(BUILD)/kernel.asm
clean:
	rm -rf -- $(BUILD)
help:
	@printf '%s\n' 'make         编译内核' 'make run     编译并启动 QEMU（输入 halt 退出）' 'make test    编译并运行自动测试' 'make debug   启动 QEMU 等待调试器' 'make gdb     连接调试器' 'make disasm  生成反汇编' 'make clean   清理构建产物' 'make V=1     显示完整编译命令'
-include $(OBJECTS:.o=.d)
