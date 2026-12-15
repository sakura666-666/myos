KERNEL_DIR := kernel
KERNEL_LINKER_SCRIPT := $(KERNEL_DIR)/arch/riscv/kernel.ld

# 在 Ubuntu 项目根目录执行；无需 sudo。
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

ARCH_FLAGS := -march=rv64gc -mabi=lp64 -mcmodel=medany -mno-relax
COMMON_FLAGS := $(ARCH_FLAGS) -ffreestanding -fno-builtin -fno-stack-protector \
-fno-pie -fno-pic -fno-omit-frame-pointer -fno-common -msmall-data-limit=0 \
-ffunction-sections -fdata-sections -I$(KERNEL_DIR)/include -g3 -O2 -MMD -MP
CFLAGS := $(COMMON_FLAGS) -std=gnu11 -Wall -Wextra -Werror

# 横向对比裸盘探针仅在独立目录 build-compare 中启用。
COMPARE_RAW ?= 0
ifeq ($(COMPARE_RAW),1)
ifneq ($(BUILD),build-compare)
$(error COMPARE_RAW=1 requires BUILD=build-compare)
endif
CFLAGS += -DEASTOS_COMPARE_RAW
endif

ASFLAGS := $(COMMON_FLAGS)
LINKFLAGS := $(ARCH_FLAGS) -nostdlib -static -no-pie -Wl,--build-id=none \
-Wl,--no-relax -Wl,-e,_entry -Wl,-T,$(KERNEL_LINKER_SCRIPT) -Wl,-Map,$(BUILD)/kernel.map

SOURCES_C := $(shell find $(KERNEL_DIR) -type f -name '*.c' | sort)
SOURCES_S := $(shell find $(KERNEL_DIR) -type f -name '*.S' | sort) user/hello.S
OBJECTS := $(patsubst %.c,$(BUILD)/%.o,$(SOURCES_C)) $(patsubst %.S,$(BUILD)/%.o,$(SOURCES_S))

HARTS ?= 1
QEMU_ARGS := -machine virt -m 128M -smp $(HARTS) -bios none -kernel $(BUILD)/kernel.elf \
-display none -serial stdio -monitor none -no-reboot

.PHONY: all check-tools prepare-data-disk run debug gdb disasm clean help
all: $(BUILD)/kernel.elf $(BUILD)/boot.tar
	@printf "内核已就绪：%s\n" "$<"

check-tools:
	@command -v $(firstword $(KCC)) >/dev/null 2>&1 || { echo '找不到交叉编译器，请看 README.md'; exit 1; }
	@$(KCC) -dumpmachine | grep -q riscv64 || { echo '需要 RISC-V 64 位交叉编译器，不能使用本机 x86 gcc'; exit 1; }

$(BUILD)/%.o: %.c | check-tools
	@mkdir -p $(dir $@)
	@printf "  CC  %s\n" "$<"
	$(if $(filter 1,$(V)),,@)$(KCC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.S | check-tools
	@mkdir -p $(dir $@)
	@printf "  AS  %s\n" "$<"
	$(if $(filter 1,$(V)),,@)$(KCC) $(ASFLAGS) -c $< -o $@

$(BUILD)/kernel.elf: $(OBJECTS) $(KERNEL_LINKER_SCRIPT) Makefile
	@printf "  LD  %s\n" "$@"
	$(if $(filter 1,$(V)),,@)$(KCC) $(LINKFLAGS) $(OBJECTS) -o $@

$(BUILD)/%.elf: user/%.S user/user.ld
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -nostdlib -static -no-pie -Wl,--build-id=none,-T,user/user.ld -o $@ $<

USER_APPS := shell.elf revision.elf

# 测试来宾 ELF 与全部回归/性能套件规则统一收口在 tests/tests.mk。
include tests/tests.mk

$(BUILD)/boot.tar: $(addprefix $(BUILD)/,$(USER_APPS)) Makefile tests/tests.mk
	tar --format=ustar -cf $@ -C $(BUILD) $(USER_APPS)

QEMU_ARGS += -global virtio-mmio.force-legacy=false -drive if=none,format=raw,readonly=on,id=bootvol,file=$(BUILD)/boot.tar -device virtio-blk-device,drive=bootvol

DATA_DISK ?= $(BUILD)/east-data.img
prepare-data-disk:
	@mkdir -p "$(dir $(DATA_DISK))"
	@truncate -s '>16M' "$(DATA_DISK)"
run debug: prepare-data-disk
QEMU_ARGS += -drive if=none,id=eastdata,file=$(DATA_DISK),format=raw,cache=writethrough -device virtio-blk-device,drive=eastdata

run: all
	$(QEMU) $(QEMU_ARGS)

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
	@printf '%s\n' \
	  'make                   编译内核与启动归档' \
	  'make run               编译并启动 QEMU（输入 halt 退出）' \
	  'make test              编译并运行全部测试：功能与边界回归、换页、调度、内存、文件系统、磁盘' \
	  'make test-mem          仅运行内存管理性能专项' \
	  'make test-sched        仅运行进程与调度性能专项' \
	  'make test-fs           仅运行文件系统性能专项' \
	  'make test-disk         仅运行虚拟磁盘块设备性能专项' \
	  'make test-explain      仅运行程序启动 I/O 解释验证' \
	  'make test-recovery     仅运行跨重启文件恢复专项' \
	  'make test-wake-mixed   运行三种后台干扰下的周期唤醒测试' \
	  'make test-compare-all  运行三版本通用对比负载' \
	  'make debug             启动 QEMU 等待调试器' \
	  'make gdb               连接调试器' \
	  'make disasm            生成反汇编' \
	  'make clean             清理构建产物' \
	  'make V=1               显示完整编译命令'

-include $(OBJECTS:.o=.d)
