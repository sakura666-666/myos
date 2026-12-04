KERNEL_DIR := kernel
KERNEL_LINKER_SCRIPT := $(KERNEL_DIR)/arch/riscv/kernel.ld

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
RESIDENT ?= 3
REPEAT ?= 3
GDB ?= gdb-multiarch
GDB_PORT ?= 12345
GDB_BIND ?= 127.0.0.1
GDB_ENDPOINT = $(GDB_BIND):$(GDB_PORT)
# 可供高级验证工具显式覆盖 KCC；日常开发无需设置。
ARCH_FLAGS := -march=rv64gc -mabi=lp64 -mcmodel=medany -mno-relax
COMMON_FLAGS := $(ARCH_FLAGS) -ffreestanding -fno-builtin -fno-stack-protector \
-fno-pie -fno-pic -fno-omit-frame-pointer -fno-common -msmall-data-limit=0 \
-ffunction-sections -fdata-sections -I$(KERNEL_DIR)/include -g3 -O2 -MMD -MP
CFLAGS := $(COMMON_FLAGS) -std=gnu11 -Wall -Wextra -Werror
CFLAGS += -DUSER_RESIDENT_PAGES=$(RESIDENT)
# The comparison probe is enabled only in a separate test build directory.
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
# Discover sources recursively so each kernel subsystem can own a directory.
SOURCES_C := $(shell find $(KERNEL_DIR) -type f -name '*.c' | sort)
SOURCES_S := $(shell find $(KERNEL_DIR) -type f -name '*.S' | sort) user/hello.S
OBJECTS := $(patsubst %.c,$(BUILD)/%.o,$(SOURCES_C)) $(patsubst %.S,$(BUILD)/%.o,$(SOURCES_S))
QEMU_ARGS := -machine virt -m 128M -smp 1 -bios none -kernel $(BUILD)/kernel.elf \
-display none -serial stdio -monitor none -no-reboot

.PHONY: all check-tools run test bench debug gdb clean disasm help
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
$(BUILD)/kernel.elf: $(OBJECTS) $(KERNEL_LINKER_SCRIPT) Makefile
	@printf "  LD  %s\n" "$@"
	$(if $(filter 1,$(V)),,@)$(KCC) $(LINKFLAGS) $(OBJECTS) -o $@

$(BUILD)/%.elf: user/%.S user/user.ld
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -nostdlib -static -no-pie -Wl,--build-id=none,-T,user/user.ld -o $@ $<

$(BUILD)/memory.elf: user/memory.c user/memory.ld
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -O2 -ffreestanding -msmall-data-limit=0 -fno-pie -nostdlib -static -no-pie -Wl,--build-id=none,-T,user/memory.ld -o $@ $<

$(BUILD)/memstress.elf: user/memstress.c user/memory.ld
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -O2 -ffreestanding -msmall-data-limit=0 -fno-pie -nostdlib -static -no-pie -Wl,--build-id=none,-T,user/memory.ld -o $@ $<

$(BUILD)/fstest.elf: user/fstest.c user/memory.ld
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -O2 -ffreestanding -msmall-data-limit=0 -fno-pie -nostdlib -static -no-pie -Wl,--build-id=none,-T,user/memory.ld -o $@ $<

$(BUILD)/dirtest.elf: user/dirtest.c user/memory.ld
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -O2 -ffreestanding -msmall-data-limit=0 -fno-pie -nostdlib -static -no-pie -Wl,--build-id=none,-T,user/memory.ld -o $@ $<

COMPARE_CASES := cmpseq cmprand cmpfs cmphot
COMPARE_PROCS := proccommon procmini procyield proccpu
COMPARE_APPS := $(addsuffix .elf,$(COMPARE_CASES) $(COMPARE_PROCS) cmpfsext)
COMPARE_ROOT := user/tests
TEST_REPEAT ?= 5
COMPARE_CFLAGS := -Os -ffreestanding -fno-builtin -Wall -Wextra -Werror -msmall-data-limit=0 -fno-pie -nostdlib -static -no-pie -Wl,--build-id=none
$(BUILD)/cmpseq.elf: CMP_CASE := 0
$(BUILD)/cmprand.elf: CMP_CASE := 1
$(BUILD)/cmpfs.elf: CMP_CASE := 2
$(BUILD)/cmphot.elf: CMP_CASE := 3
$(addprefix $(BUILD)/,$(addsuffix .elf,$(COMPARE_CASES))): $(COMPARE_ROOT)/guest/compare.c user/memory.ld Makefile | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(COMPARE_CFLAGS) -DCOMPARE_CASE=$(CMP_CASE) -Wl,-T,user/memory.ld -o $@ $<
$(BUILD)/proccommon.elf: PROC_COMMON := 0
$(BUILD)/procmini.elf: PROC_COMMON := 1
$(BUILD)/procyield.elf: PROC_COMMON := 2
$(BUILD)/proccpu.elf: PROC_COMMON := 3
$(addprefix $(BUILD)/,$(addsuffix .elf,$(COMPARE_PROCS))): $(COMPARE_ROOT)/guest/proc_common.c user/user.ld Makefile | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(COMPARE_CFLAGS) -DPROC_COMMON=$(PROC_COMMON) -Wl,-T,user/user.ld -o $@ $<
$(BUILD)/cmpfsext.elf: $(COMPARE_ROOT)/guest/cmp_fs_ext.c user/memory.ld Makefile | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(COMPARE_CFLAGS) -Wl,-T,user/memory.ld -o $@ $<

USER_APPS := diskhello.elf shell.elf memory.elf memstress.elf fstest.elf dirtest.elf counter.elf $(COMPARE_APPS)
$(BUILD)/boot.tar: $(addprefix $(BUILD)/,$(USER_APPS)) Makefile
	tar --format=ustar -cf $@ -C $(BUILD) $(USER_APPS)

QEMU_ARGS += -global virtio-mmio.force-legacy=false -drive if=none,format=raw,readonly=on,id=bootvol,file=$(BUILD)/boot.tar -device virtio-blk-device,drive=bootvol

DATA_DISK ?= $(BUILD)/east-data.img
$(DATA_DISK):
	@mkdir -p $(dir $@)
	@test -e $@ || truncate -s 4M $@
run debug: $(DATA_DISK)
QEMU_ARGS += -drive if=none,id=eastdata,file=$(DATA_DISK),format=raw,cache=writethrough -device virtio-blk-device,drive=eastdata

run: all
	$(QEMU) $(QEMU_ARGS)
test: all
	$(PYTHON) tests/smoke.py --qemu $(QEMU) --kernel $(BUILD)/kernel.elf
bench: all
	$(PYTHON) tests/bench.py --qemu $(QEMU) --kernel $(BUILD)/kernel.elf --repeat $(REPEAT)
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
	@printf '%s\n' 'make         编译内核' 'make run     编译并启动 QEMU（输入 halt 退出）' 'make test    编译并运行自动测试' 'make bench   跑换页基准并生成 build/bench.csv' 'make debug   启动 QEMU 等待调试器' 'make gdb     连接调试器' 'make disasm  生成反汇编' 'make clean   清理构建产物' 'make V=1     显示完整编译命令'
-include $(OBJECTS:.o=.d)

.PHONY: build-compare-all test-compare-all
build-compare-all:
	$(MAKE) BUILD=build-compare COMPARE_RAW=1 all
test-compare-all: build-compare-all
	$(PYTHON) -u $(COMPARE_ROOT)/host/compare_all.py --qemu "$(QEMU)" --target try2=build-compare/kernel.elf --repeat "$(TEST_REPEAT)"
