# EastOS 测试构建与自动化回归套件（由根目录 Makefile 引入）。

TEST_ROOT := tests
COMPARE_ROOT := $(TEST_ROOT)
TEST_REPEAT ?= 5
TEST_ARGS = --qemu "$(QEMU)" --kernel "$(BUILD)/kernel.elf" --repeat "$(TEST_REPEAT)"

.PHONY: test test-mem test-sched test-fs test-disk test-explain test-recovery \
        test-wake-mixed build-compare-all test-compare-all test-fs-capacity

$(BUILD)/counter.elf $(BUILD)/diskhello.elf: $(BUILD)/%.elf: $(TEST_ROOT)/guest/%.S user/user.ld
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -nostdlib -static -no-pie -Wl,--build-id=none,-T,user/user.ld -o $@ $<

$(BUILD)/user/hello.o: $(TEST_ROOT)/guest/workers.inc

$(BUILD)/memseq.elf: MEMORY_FLAGS := -DMEMORY_SEQUENTIAL
$(BUILD)/memory.elf $(BUILD)/memseq.elf: $(TEST_ROOT)/guest/memory.c user/memory.ld
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(MEMORY_FLAGS) -O2 -ffreestanding -msmall-data-limit=0 -fno-pie -nostdlib -static -no-pie -Wl,--build-id=none,-T,user/memory.ld -o $@ $<

MEMTEST_CFLAGS := -O2 -std=gnu11 -Wall -Wextra -Werror -ffreestanding -msmall-data-limit=0 \
-fno-pie -nostdlib -static -no-pie -Wl,--build-id=none,-T,user/memory.ld

ifeq ($(COMPARE_RAW),1)
COMPARE_CASES := cmpseq cmprand cmpfs cmphot
COMPARE_PROCS := proccommon procmini procyield proccpu
COMPARE_APPS := $(addsuffix .elf,$(COMPARE_CASES) $(COMPARE_PROCS) cmpfsext)
COMPARE_CFLAGS := -Os -ffreestanding -fno-builtin -Wall -Wextra -Werror -msmall-data-limit=0 -fno-pie -nostdlib -static -no-pie -Wl,--build-id=none
$(BUILD)/cmpseq.elf: CMP_CASE := 0
$(BUILD)/cmprand.elf: CMP_CASE := 1
$(BUILD)/cmpfs.elf: CMP_CASE := 2
$(BUILD)/cmphot.elf: CMP_CASE := 3
$(addprefix $(BUILD)/,$(addsuffix .elf,$(COMPARE_CASES))): $(COMPARE_ROOT)/guest/compare.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(COMPARE_CFLAGS) -DCOMPARE_CASE=$(CMP_CASE) -Wl,-T,user/memory.ld -o $@ $<
$(BUILD)/proccommon.elf: PROC_COMMON := 0
$(BUILD)/procmini.elf: PROC_COMMON := 1
$(BUILD)/procyield.elf: PROC_COMMON := 2
$(BUILD)/proccpu.elf: PROC_COMMON := 3
$(addprefix $(BUILD)/,$(addsuffix .elf,$(COMPARE_PROCS))): $(COMPARE_ROOT)/guest/proc_common.c user/user.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(COMPARE_CFLAGS) -DPROC_COMMON=$(PROC_COMMON) -Wl,-T,user/user.ld -o $@ $<
$(BUILD)/cmpfsext.elf: $(COMPARE_ROOT)/guest/cmp_fs_ext.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(COMPARE_CFLAGS) -Wl,-T,user/memory.ld -o $@ $<

USER_APPS := diskhello.elf shell.elf memory.elf memseq.elf counter.elf $(COMPARE_APPS)
else
$(BUILD)/eofprobe.elf $(BUILD)/readback.elf: $(TEST_ROOT)/guest/read_paging.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(MEMTEST_CFLAGS) $(READ_FLAGS) -o $@ $<

$(BUILD)/readback.elf: READ_FLAGS := -DREADBACK
$(BUILD)/memory-full.elf: $(TEST_ROOT)/guest/memreg.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(MEMTEST_CFLAGS) -o $@ $<
$(BUILD)/memory-dirty.elf: $(TEST_ROOT)/guest/memreg.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -DMEMREG_DIRTY $(MEMTEST_CFLAGS) -o $@ $<
$(BUILD)/membhot.elf: $(TEST_ROOT)/guest/mem_perf.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -DMEM_PERF_CASE=0 $(MEMTEST_CFLAGS) -o $@ $<
$(BUILD)/membadj.elf: $(TEST_ROOT)/guest/mem_perf.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -DMEM_PERF_CASE=1 $(MEMTEST_CFLAGS) -o $@ $<
$(BUILD)/membskip.elf: $(TEST_ROOT)/guest/mem_perf.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -DMEM_PERF_CASE=2 $(MEMTEST_CFLAGS) -o $@ $<
$(BUILD)/membsolo.elf: $(TEST_ROOT)/guest/mem_perf.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -DMEM_PERF_CASE=3 $(MEMTEST_CFLAGS) -o $@ $<
$(BUILD)/membmix.elf: $(TEST_ROOT)/guest/mem_perf.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -DMEM_PERF_CASE=4 $(MEMTEST_CFLAGS) -o $@ $<
$(BUILD)/membscan.elf: $(TEST_ROOT)/guest/mem_perf.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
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
$(PROC_TARGETS): $(TEST_ROOT)/guest/sched_load.c user/user.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -DSCHED_LOAD=$(SCHED_LOAD) $(subst user/memory.ld,user/user.ld,$(MEMTEST_CFLAGS)) -o $@ $<

FS_APPS := fsseq fsmeta fsmixed fscl1 fscl2 fscl4 fsclwork
FS_TARGETS := $(addprefix $(BUILD)/,$(addsuffix .elf,$(FS_APPS)))
$(BUILD)/fsseq.elf: FILEBENCH_CASE := 0
$(BUILD)/fsmeta.elf: FILEBENCH_CASE := 1
$(BUILD)/fsmixed.elf: FILEBENCH_CASE := 2
$(addprefix $(BUILD)/,fsseq.elf fsmeta.elf fsmixed.elf): $(TEST_ROOT)/guest/files_bench.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(filter-out -O2,$(MEMTEST_CFLAGS)) -Os -fno-builtin -DFILEBENCH_CASE=$(FILEBENCH_CASE) -o $@ $<
$(BUILD)/fscl1.elf: FS_CLIENTS := 1
$(BUILD)/fscl2.elf: FS_CLIENTS := 2
$(BUILD)/fscl4.elf: FS_CLIENTS := 4
$(BUILD)/fsclwork.elf: FS_CLIENTS := 0
$(addprefix $(BUILD)/,fscl1.elf fscl2.elf fscl4.elf fsclwork.elf): $(TEST_ROOT)/guest/fs_clients.c user/user.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(subst user/memory.ld,user/user.ld,$(MEMTEST_CFLAGS)) -fno-builtin -DFS_CLIENTS=$(FS_CLIENTS) -o $@ $<

# 第二步 ABI 自测：多级目录 / 改名移动 / 删除 / seek 空洞 / 追加截断 / 独占创建 / 满盘回收。
# 来宾代码段只有 4 KiB，所以按目录与文件拆成两个程序。
FSOPS_CFLAGS := -Os -std=gnu11 -Wall -Wextra -Werror -ffreestanding -msmall-data-limit=0 \
-fno-pie -nostdlib -static -no-pie -Wl,--build-id=none,-T,user/memory.ld
FSOPS_APPS := contracts.elf fsdir.elf fsfile.elf fsseek.elf fschunk.elf fshold.elf fsafter.elf fsfill.elf fsverify.elf \
fsseed.elf fsdata.elf fspower.elf fspowercheck.elf fspage.elf fspagecheck.elf fsgap.elf
$(BUILD)/fsgap.elf: $(TEST_ROOT)/guest/fs_gap.c user/user.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(subst user/memory.ld,user/user.ld,$(FSOPS_CFLAGS)) -o $@ $<
$(BUILD)/fsdir.elf: $(TEST_ROOT)/guest/fs_dir.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(FSOPS_CFLAGS) -o $@ $<
$(BUILD)/fsfile.elf: $(TEST_ROOT)/guest/fs_file.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(FSOPS_CFLAGS) -o $@ $<
$(BUILD)/contracts.elf: $(TEST_ROOT)/guest/contracts.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(FSOPS_CFLAGS) -o $@ $<

$(BUILD)/fsseek.elf: $(TEST_ROOT)/guest/fs_seek.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(FSOPS_CFLAGS) -o $@ $<
$(BUILD)/fschunk.elf: $(TEST_ROOT)/guest/fs_chunk.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(FSOPS_CFLAGS) -o $@ $<
$(BUILD)/fshold.elf: $(TEST_ROOT)/guest/fs_hold.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(FSOPS_CFLAGS) -o $@ $<
$(BUILD)/fsafter.elf: $(TEST_ROOT)/guest/fs_after.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(FSOPS_CFLAGS) -o $@ $<
$(BUILD)/fsfill.elf: $(TEST_ROOT)/guest/fs_fill.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(FSOPS_CFLAGS) -o $@ $<
$(BUILD)/fsverify.elf: $(TEST_ROOT)/guest/fs_verify.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(FSOPS_CFLAGS) -o $@ $<
$(BUILD)/fsseed.elf: $(TEST_ROOT)/guest/fs_seed.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(FSOPS_CFLAGS) -o $@ $<
$(BUILD)/fsdata.elf: $(TEST_ROOT)/guest/fs_data.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(FSOPS_CFLAGS) -o $@ $<
$(BUILD)/fspower.elf: $(TEST_ROOT)/guest/fs_power.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(FSOPS_CFLAGS) -o $@ $<
$(BUILD)/fspowercheck.elf: $(TEST_ROOT)/guest/fs_power_check.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(FSOPS_CFLAGS) -o $@ $<
$(BUILD)/fspage.elf: $(TEST_ROOT)/guest/fs_page.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(FSOPS_CFLAGS) -o $@ $<
$(BUILD)/fspagecheck.elf: $(TEST_ROOT)/guest/fs_page_check.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(FSOPS_CFLAGS) -o $@ $<

USER_APPS := diskhello.elf shell.elf memory.elf memseq.elf counter.elf \
memory-full.elf memory-dirty.elf eofprobe.elf readback.elf membhot.elf membadj.elf membskip.elf membsolo.elf membmix.elf membscan.elf $(notdir $(PROC_TARGETS)) $(notdir $(FS_TARGETS)) $(FSOPS_APPS)
endif

$(BUILD)/wakecpu.elf: WAKE_FLAGS := -DWAKE_WORKER
$(BUILD)/wakecpu.elf $(BUILD)/wakeprobe.elf: $(TEST_ROOT)/guest/wakeup.c user/user.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -Os -ffreestanding -fno-builtin -msmall-data-limit=0 -fno-pie -nostdlib -static -no-pie -Wl,--build-id=none $(WAKE_FLAGS) -Wl,-T,user/user.ld -o $@ $<

$(BUILD)/wakescan.elf: MIX_LD := user/memory.ld
$(BUILD)/wakewrite.elf: MIX_LD := user/user.ld
$(BUILD)/wakescan.elf: MIX_FLAGS := -DWAKE_SCAN
$(BUILD)/wakewrite.elf: MIX_FLAGS := -DWAKE_WRITER
$(BUILD)/wakescan.elf $(BUILD)/wakewrite.elf: $(TEST_ROOT)/guest/wakeup.c user/memory.ld user/user.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(subst user/memory.ld,$(MIX_LD),$(MEMTEST_CFLAGS)) -fno-builtin -DWAKE_WORKER $(MIX_FLAGS) -o $@ $<

$(BUILD)/memphase.elf: $(TEST_ROOT)/guest/mem_perf.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -DMEM_PERF_CASE=6 $(MEMTEST_CFLAGS) -o $@ $<

$(BUILD)/memsteady.elf: $(TEST_ROOT)/guest/mem_perf.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) -DMEM_PERF_CASE=7 $(MEMTEST_CFLAGS) -o $@ $<

USER_APPS += revision.elf wakecpu.elf wakeprobe.elf memphase.elf memsteady.elf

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
$(PYTHON) -u $(TEST_ROOT)/host/fs_ops.py $(TEST_ARGS) || status=1; \
$(PYTHON) -u $(TEST_ROOT)/host/fs_robust.py $(TEST_ARGS) || status=1; \
$(PYTHON) -u $(TEST_ROOT)/host/fs_power.py $(TEST_ARGS) || status=1; \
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
	$(PYTHON) -u $(TEST_ROOT)/host/contracts.py --qemu "$(QEMU)" --kernel "$(BUILD)/kernel.elf" || status=1; \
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

test-explain: all
	$(PYTHON) $(TEST_ROOT)/host/explain.py --qemu "$(QEMU)" --kernel "$(BUILD)/kernel.elf"

test-fs: all
	@$(run_fs_tests)

test-fsops: all
	$(PYTHON) -u $(TEST_ROOT)/host/fs_ops.py $(TEST_ARGS)

test-fs-robust: all
	$(PYTHON) -u $(TEST_ROOT)/host/fs_robust.py $(TEST_ARGS)

test-fs-power: all
	$(PYTHON) -u $(TEST_ROOT)/host/fs_power.py $(TEST_ARGS)

test-mem: all
	@$(run_memory_tests)

$(BUILD)/limits.elf: $(TEST_ROOT)/guest/limits.c user/memory.ld Makefile $(TEST_ROOT)/tests.mk | check-tools
	@mkdir -p $(BUILD)
	$(KCC) $(ARCH_FLAGS) $(FSOPS_CFLAGS) -o $@ $<

.PHONY: test-limits
test-limits: all $(BUILD)/limits.elf
	$(PYTHON) -u $(TEST_ROOT)/host/limits.py --qemu "$(QEMU)" --kernel "$(BUILD)/kernel.elf"

.PHONY: test-contracts
test-contracts: all
	$(PYTHON) -u $(TEST_ROOT)/host/contracts.py --qemu "$(QEMU)" --kernel "$(BUILD)/kernel.elf"

test-recovery: all
	$(PYTHON) $(TEST_ROOT)/host/recovery.py --qemu "$(QEMU)" --kernel "$(BUILD)/kernel.elf"

test-wake-mixed: all $(BUILD)/wakescan.elf $(BUILD)/wakewrite.elf
	$(PYTHON) $(TEST_ROOT)/host/wake_mixed.py --kernel $(BUILD)/kernel.elf --qemu "$(QEMU)" --rounds $(TEST_REPEAT) $(if $(WAKE_CSV),--csv "$(WAKE_CSV)")

build-compare-all:
	$(MAKE) BUILD=build-compare COMPARE_RAW=1 all

test-compare-all: build-compare-all
	$(PYTHON) -u $(COMPARE_ROOT)/host/compare_all.py --qemu "$(QEMU)" --target try1=build-compare/kernel.elf --repeat "$(TEST_REPEAT)"

# Independent capacity audit: copy the separately distributed script into tests/.
FS_CAPACITY_MODE ?= quick
FS_CAPACITY_SEED ?= 20261207
# 独立验收工具：显式告知扩展 ABI 的编号与句柄上限，避免它只能"枚举识别"。
FS_CAPACITY_ABI ?= MKDIR=21 DIRLIST=22 RENAME=23 UNLINK=24 SEEK=25 APPEND=26 TRUNC=27 EXCL=28
FS_CAPACITY_FD_LIMIT ?= 16
FS_CAPACITY_REGRESSIONS ?= 0
test-fs-capacity:
	@test -f $(TEST_ROOT)/fs_capacity_check.py || { echo '缺少独立验收工具：请将 fs_capacity_check.py 放入 tests/ 后重试。'; exit 2; }
	@$(MAKE) --no-print-directory "$(BUILD)/kernel.elf"
	@FS_CAPACITY_FD_LIMIT="$(FS_CAPACITY_FD_LIMIT)" FS_CAPACITY_REGRESSIONS="$(FS_CAPACITY_REGRESSIONS)" \
	  $(PYTHON) -u $(TEST_ROOT)/fs_capacity_check.py --mode "$(FS_CAPACITY_MODE)" --seed "$(FS_CAPACITY_SEED)" --cc "$(KCC)" --arch="$(ARCH_FLAGS)" --qemu "$(QEMU)" --kernel "$(BUILD)/kernel.elf" $(if $(strip $(FS_CAPACITY_ABI)),--abi "$(FS_CAPACITY_ABI)")
