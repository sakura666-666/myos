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
TEST_ROOT := user/tests
COMPARE_ROOT := $(TEST_ROOT)
TEST_REPEAT ?= 5
TEST_ARGS = --qemu "$(QEMU)" --kernel "$(BUILD)/kernel.elf" --repeat "$(TEST_REPEAT)"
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

.PHONY: all check-tools run test test-mem test-sched test-fs test-disk debug gdb clean disasm help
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

$(BUILD)/counter.elf $(BUILD)/diskhello.elf: $(BUILD)/%.elf: $(TEST_ROOT)/guest/%.S user/user.ld
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -nostdlib -static -no-pie -Wl,--build-id=none,-T,user/user.ld -o $@ $<

$(BUILD)/user/hello.o: $(TEST_ROOT)/guest/workers.inc

$(BUILD)/memseq.elf: MEMORY_FLAGS := -DMEMORY_SEQUENTIAL
$(BUILD)/memory.elf $(BUILD)/memseq.elf: $(TEST_ROOT)/guest/memory.c user/memory.ld
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(MEMORY_FLAGS) -O2 -ffreestanding -msmall-data-limit=0 -fno-pie -nostdlib -static -no-pie -Wl,--build-id=none,-T,user/memory.ld -o $@ $<

ifeq ($(COMPARE_RAW),1)
COMPARE_CASES := cmpseq cmprand cmpfs cmphot
COMPARE_PROCS := proccommon procmini procyield proccpu
COMPARE_APPS := $(addsuffix .elf,$(COMPARE_CASES) $(COMPARE_PROCS) cmpfsext)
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

USER_APPS := diskhello.elf shell.elf memory.elf memseq.elf counter.elf $(COMPARE_APPS)
else
MEMTEST_CFLAGS := -O2 -std=gnu11 -Wall -Wextra -Werror -ffreestanding -msmall-data-limit=0 \
-fno-pie -nostdlib -static -no-pie -Wl,--build-id=none,-T,user/memory.ld
$(BUILD)/eofprobe.elf $(BUILD)/readback.elf: $(TEST_ROOT)/guest/read_paging.c user/memory.ld Makefile | check-tools
	$(KCC) $(ARCH_FLAGS) $(MEMTEST_CFLAGS) $(READ_FLAGS) -o $@ $<

$(BUILD)/readback.elf: READ_FLAGS := -DREADBACK
$(BUILD)/memory-full.elf: $(TEST_ROOT)/guest/memreg.c user/memory.ld Makefile | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(MEMTEST_CFLAGS) -o $@ $<
$(BUILD)/memory-dirty.elf: $(TEST_ROOT)/guest/memreg.c user/memory.ld Makefile | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -DMEMREG_DIRTY $(MEMTEST_CFLAGS) -o $@ $<
$(BUILD)/membhot.elf: $(TEST_ROOT)/guest/mem_perf.c user/memory.ld Makefile | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -DMEM_PERF_CASE=0 $(MEMTEST_CFLAGS) -o $@ $<
$(BUILD)/membadj.elf: $(TEST_ROOT)/guest/mem_perf.c user/memory.ld Makefile | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -DMEM_PERF_CASE=1 $(MEMTEST_CFLAGS) -o $@ $<
$(BUILD)/membskip.elf: $(TEST_ROOT)/guest/mem_perf.c user/memory.ld Makefile | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -DMEM_PERF_CASE=2 $(MEMTEST_CFLAGS) -o $@ $<
$(BUILD)/membsolo.elf: $(TEST_ROOT)/guest/mem_perf.c user/memory.ld Makefile | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -DMEM_PERF_CASE=3 $(MEMTEST_CFLAGS) -o $@ $<
$(BUILD)/membmix.elf: $(TEST_ROOT)/guest/mem_perf.c user/memory.ld Makefile | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -DMEM_PERF_CASE=4 $(MEMTEST_CFLAGS) -o $@ $<
$(BUILD)/membscan.elf: $(TEST_ROOT)/guest/mem_perf.c user/memory.ld Makefile | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -DMEM_PERF_CASE=5 $(MEMTEST_CFLAGS) -o $@ $<

PROC_APPS := sclife scpressure scsteady scyield sctiny sccpu scywork
PROC_TARGETS := $(addprefix $(BUILD)/,$(addsuffix .elf,$(PROC_APPS)))
$(BUILD)/sclife.elf: SCHED_LOAD := 0
$(BUILD)/scpressure.elf: SCHED_LOAD := 1
$(BUILD)/scsteady.elf: SCHED_LOAD := 2
$(BUILD)/scyield.elf: SCHED_LOAD := 3
$(BUILD)/sctiny.elf: SCHED_LOAD := 4
$(BUILD)/sccpu.elf: SCHED_LOAD := 5
$(BUILD)/scywork.elf: SCHED_LOAD := 6
$(PROC_TARGETS): $(TEST_ROOT)/guest/sched_load.c user/user.ld Makefile | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -DSCHED_LOAD=$(SCHED_LOAD) $(subst user/memory.ld,user/user.ld,$(MEMTEST_CFLAGS)) -o $@ $<

FS_APPS := fsseq fsmeta fsmixed fscl1 fscl2 fscl4 fsclwork
FS_TARGETS := $(addprefix $(BUILD)/,$(addsuffix .elf,$(FS_APPS)))
$(BUILD)/fsseq.elf: FILEBENCH_CASE := 0
$(BUILD)/fsmeta.elf: FILEBENCH_CASE := 1
$(BUILD)/fsmixed.elf: FILEBENCH_CASE := 2
$(addprefix $(BUILD)/,fsseq.elf fsmeta.elf fsmixed.elf): $(TEST_ROOT)/guest/files_bench.c user/memory.ld Makefile | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(filter-out -O2,$(MEMTEST_CFLAGS)) -Os -fno-builtin -DFILEBENCH_CASE=$(FILEBENCH_CASE) -o $@ $<
$(BUILD)/fscl1.elf: FS_CLIENTS := 1
$(BUILD)/fscl2.elf: FS_CLIENTS := 2
$(BUILD)/fscl4.elf: FS_CLIENTS := 4
$(BUILD)/fsclwork.elf: FS_CLIENTS := 0
$(addprefix $(BUILD)/,fscl1.elf fscl2.elf fscl4.elf fsclwork.elf): $(TEST_ROOT)/guest/fs_clients.c user/user.ld Makefile | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(subst user/memory.ld,user/user.ld,$(MEMTEST_CFLAGS)) -fno-builtin -DFS_CLIENTS=$(FS_CLIENTS) -o $@ $<

USER_APPS := diskhello.elf shell.elf memory.elf memseq.elf counter.elf \
memory-full.elf memory-dirty.elf eofprobe.elf readback.elf membhot.elf membadj.elf membskip.elf membsolo.elf membmix.elf membscan.elf $(notdir $(PROC_TARGETS)) $(notdir $(FS_TARGETS))
endif
$(BUILD)/wakecpu.elf: WAKE_FLAGS := -DWAKE_WORKER
$(BUILD)/wakecpu.elf $(BUILD)/wakeprobe.elf: $(TEST_ROOT)/guest/wakeup.c user/user.ld Makefile | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -Os -ffreestanding -fno-builtin -msmall-data-limit=0 -fno-pie -nostdlib -static -no-pie -Wl,--build-id=none $(WAKE_FLAGS) -Wl,-T,user/user.ld -o $@ $<

$(BUILD)/wakescan.elf: MIX_LD := user/memory.ld
$(BUILD)/wakewrite.elf: MIX_LD := user/user.ld
$(BUILD)/wakescan.elf: MIX_FLAGS := -DWAKE_SCAN
$(BUILD)/wakewrite.elf: MIX_FLAGS := -DWAKE_WRITER
$(BUILD)/wakescan.elf $(BUILD)/wakewrite.elf: $(TEST_ROOT)/guest/wakeup.c user/memory.ld user/user.ld Makefile | check-tools
	$(KCC) $(ARCH_FLAGS) $(subst user/memory.ld,$(MIX_LD),$(MEMTEST_CFLAGS)) -fno-builtin -DWAKE_WORKER $(MIX_FLAGS) -o $@ $<

$(BUILD)/memphase.elf: $(TEST_ROOT)/guest/mem_perf.c user/memory.ld Makefile | check-tools
	$(KCC) $(ARCH_FLAGS) -DMEM_PERF_CASE=6 $(MEMTEST_CFLAGS) -o $@ $<

$(BUILD)/memsteady.elf: $(TEST_ROOT)/guest/mem_perf.c user/memory.ld Makefile | check-tools
	$(KCC) $(ARCH_FLAGS) -DMEM_PERF_CASE=7 $(MEMTEST_CFLAGS) -o $@ $<

USER_APPS += revision.elf wakecpu.elf wakeprobe.elf memphase.elf memsteady.elf

$(BUILD)/boot.tar: $(addprefix $(BUILD)/,$(USER_APPS)) Makefile
	tar --format=ustar -cf $@ -C $(BUILD) $(USER_APPS)

QEMU_ARGS += -global virtio-mmio.force-legacy=false -drive if=none,format=raw,readonly=on,id=bootvol,file=$(BUILD)/boot.tar -device virtio-blk-device,drive=bootvol

DATA_DISK ?= $(BUILD)/east-data.img
.PHONY: prepare-data-disk
prepare-data-disk:
	@mkdir -p "$(dir $(DATA_DISK))"
	@truncate -s '>16M' "$(DATA_DISK)"
run debug: prepare-data-disk
QEMU_ARGS += -drive if=none,id=eastdata,file=$(DATA_DISK),format=raw,cache=writethrough -device virtio-blk-device,drive=eastdata

run: all
	$(QEMU) $(QEMU_ARGS)
# 保留各套件自身的正确性门槛；单套失败不吞掉其余套件的诊断结果。
define run_process_tests
status=0; \
$(PYTHON) -u $(TEST_ROOT)/host/sched_bench.py $(TEST_ARGS) || status=1; \
$(PYTHON) -u $(TEST_ROOT)/host/proc_bench.py $(TEST_ARGS) || status=1; \
test "$$status" -eq 0
endef
define run_memory_tests
status=0; \
$(PYTHON) -u $(TEST_ROOT)/host/mem_bench.py $(TEST_ARGS) || status=1; \
$(PYTHON) -u $(TEST_ROOT)/host/mem_strategies.py $(TEST_ARGS) || status=1; \
test "$$status" -eq 0
endef
define run_fs_tests
status=0; \
$(PYTHON) -u $(TEST_ROOT)/host/fs_bench.py $(TEST_ARGS) || status=1; \
$(PYTHON) -u $(TEST_ROOT)/host/fs_clients.py $(TEST_ARGS) || status=1; \
test "$$status" -eq 0
endef
define run_disk_tests
$(PYTHON) -u $(TEST_ROOT)/host/disk_bench.py $(TEST_ARGS)
endef
test: all
	@status=0; \
	printf '\n[1/6] 启动、功能回归与换页性能\n'; \
	$(PYTHON) -u $(TEST_ROOT)/host/smoke.py $(TEST_ARGS) --performance || status=1; \
	$(PYTHON) $(TEST_ROOT)/host/explain.py --qemu "$(QEMU)" --kernel "$(BUILD)/kernel.elf" || status=1; \
	$(PYTHON) $(TEST_ROOT)/host/recovery.py --qemu "$(QEMU)" --kernel "$(BUILD)/kernel.elf" || status=1; \
	printf '\n[2/6] 内存正确性与边界回归\n'; \
	$(PYTHON) -u $(TEST_ROOT)/host/mem_regress.py --qemu "$(QEMU)" --kernel "$(BUILD)/kernel.elf" || status=1; \
	printf '\n[3/6] 进程调度性能\n'; \
	( $(run_process_tests) ) || status=1; \
	printf '\n[4/6] 内存管理性能\n'; \
	( $(run_memory_tests) ) || status=1; \
	printf '\n[5/6] 文件系统性能\n'; \
	( $(run_fs_tests) ) || status=1; \
	printf '\n[6/6] 磁盘块设备性能\n'; \
	( $(run_disk_tests) ) || status=1; \
	if [ "$$status" -eq 0 ]; then printf '\n[全套通过] 所有测试套件完成。\n'; \
	else printf '\n[全套失败] 至少一个套件失败，请查看对应阶段。\n'; fi; \
	exit $$status
test-sched: all
	@$(run_process_tests)
test-disk: all
	@$(run_disk_tests)
.PHONY: test-explain
test-explain: all
	$(PYTHON) $(TEST_ROOT)/host/explain.py --qemu "$(QEMU)" --kernel "$(BUILD)/kernel.elf"
test-fs: all
	@$(run_fs_tests)
test-mem: all
	@$(run_memory_tests)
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
	@printf '%s\n' 'make         编译内核' 'make run     编译并启动 QEMU（输入 halt 退出）' 'make test    编译并运行全部测试：功能与边界回归、换页、调度、内存、文件系统、磁盘' 'make test-mem  仅运行内存管理性能专项' 'make test-sched  仅运行进程与调度性能专项' 'make test-fs  仅运行文件系统性能专项' 'make test-disk  仅运行虚拟磁盘块设备性能专项' 'make test-compare-all  运行三版本通用对比负载' 'make debug   启动 QEMU 等待调试器' 'make gdb     连接调试器' 'make disasm  生成反汇编' 'make clean   清理构建产物' 'make V=1     显示完整编译命令'
-include $(OBJECTS:.o=.d)

.PHONY: build-compare-all test-compare-all
build-compare-all:
	$(MAKE) BUILD=build-compare COMPARE_RAW=1 all
test-compare-all: build-compare-all
	$(PYTHON) -u $(COMPARE_ROOT)/host/compare_all.py --qemu "$(QEMU)" --target try1=build-compare/kernel.elf --repeat "$(TEST_REPEAT)"

.PHONY: test-recovery
test-recovery: all
	$(PYTHON) $(TEST_ROOT)/host/recovery.py --qemu "$(QEMU)" --kernel "$(BUILD)/kernel.elf"

.PHONY: test-wake-mixed
test-wake-mixed: all $(BUILD)/wakescan.elf $(BUILD)/wakewrite.elf
	$(PYTHON) $(TEST_ROOT)/host/wake_mixed.py --kernel $(BUILD)/kernel.elf --qemu "$(QEMU)" --rounds $(TEST_REPEAT) $(if $(WAKE_CSV),--csv "$(WAKE_CSV)")

# Independent capacity audit: copy the separately distributed script into tests/.
FS_CAPACITY_MODE ?= quick
FS_CAPACITY_SEED ?= 20261207
FS_CAPACITY_ABI ?= MKDIR=auto DIRLIST=auto RENAME=auto UNLINK=auto SEEK=auto APPEND=auto TRUNC=auto EXCL=auto
FS_CAPACITY_REGRESSIONS ?= 1
.PHONY: test-fs-capacity
test-fs-capacity:
	@test -f tests/fs_capacity_check.py || { echo '缺少独立验收工具：请将 fs_capacity_check.py 放入 tests/ 后重试。'; exit 2; }
	@$(MAKE) --no-print-directory "$(BUILD)/kernel.elf"
	@FS_CAPACITY_ABI="$(FS_CAPACITY_ABI)" FS_CAPACITY_REGRESSIONS="$(FS_CAPACITY_REGRESSIONS)" $(PYTHON) -u tests/fs_capacity_check.py --mode "$(FS_CAPACITY_MODE)" --seed "$(FS_CAPACITY_SEED)" --cc "$(KCC)" --arch="$(ARCH_FLAGS)" --qemu "$(QEMU)" --kernel "$(BUILD)/kernel.elf"
