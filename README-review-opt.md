# EastOS 独立审查与三项核心优化记录

本文记录基于 `try1@93bf6b5` 的独立技术审查结论，以及在 `try1@fe9bd1f` 上落地的三项优化实现、全套回归验证与实测对照数据，便于后续合并进 `README-competition.md` 与报名/答辩材料。

---

## 一、项目定位建议（可直接用于报名材料）

> **EastOS 是一款面向单核、有限驻留内存与同步块设备的 RISC-V 可观测教学优化内核：它在严格资源预算下以按需成组 I/O、到期优先调度和 3 KiB 跨重启选择性撤回改进内核策略，并在真实运行中以事件级计数直接呈现每项策略节省的资源与付出的代价。**

- 将“可视内核”收束为“**可观测教学优化内核**”，更准确地贴合串口监视器（`explain` / `memobserve`）、终端跨轮对照与离线 HTML 图表的真实形态，避免评审误解为带 GUI/帧缓冲的桌面内核。

---

## 二、本次落地的三项优化（`try1@fe9bd1f`）

### 优化 1：稳态满槽冷干净页回收成组换入

- **原问题**：原 `read_page_group()`（`kernel/mm/vm.c`）要求进程当前存在 16 个空闲驻留槽，而每进程总驻留槽为 32 个（128 KiB），且 `data_page()` 满槽后只原地替换、不释放空槽。导致任何进程在冷启动第 16 页触发一次成组换入后，稳态满槽阶段完全退化为 4 KiB 单页换入（`memseq.elf` 32 次机会回退 31 次，`memsteady.elf` 稳态纯顺扫 5 次机会全部回退）。
- **实现方案**：
  - `kernel/mm/vm.c` 的 `read_page_group()` 在空槽不足 16 个时，从 Clock 指针 `t->hand` 起只读扫描挑选**未访问且干净**（`!(PTE_A | PTE_D)`）的冷页槽位；
  - 仅在 `page_alloc_block()` 和 `swap_read_block()`（64 KiB 整块读）均成功后，才调用 `mem_observe_access(..., leaving=true)` 更新预读去向、清空旧 PTE、释放旧页框并推进 `t->hand`；
  - 若可用冷干净槽不足 16 个，不修改任何 PTE 或指针，直接无副作用回退到 4 KiB 单页路径——**不驱逐读热页、不触发脏页写回风暴**。
- **实测对照（单核 QEMU virt，128 MiB RAM，10 MHz 时钟）**：

| 负载与指标 | 优化前（仅空槽） | 优化后（稳态冷干净页回收） | 变化 |
| --- | ---: | ---: | ---: |
| `memsteady.elf` 稳态纯顺扫（96 页，32/32 满槽后）缺页 / 交换读请求 | `96` / `96`（成组 0，槽不足回退 5） | **`51` / `51`**（成组 3，回退 0，预读 45/45 命中） | **−46.9%** |
| `memphase.elf` `jump` 阶段（48 页顺扫）交换读请求 | `48` | **`33`** | **−31.3%** |
| `memphase.elf` 三段合计中位耗时（3 轮） | `4685.7 μs`（单页） | **`4247.2 μs`**（成组） | **−9.4%** |
| `memseq.elf` 两轮成组成功率 / 少发请求数 | `3.1%`（2/64），少发 30 次 | **`52.2%`（24/46），少发 360 次** | **成组 ×12** |
| `memory.elf` 两轮成组次数 | `4` 次 | **`8` 次** | **×2** |
| `membmix.elf` 扫描进程交换读请求 / 热进程缺页 | `497` / `0` | **`272` / `0`** | **−45.3%，热集 0 伤害** |

---

### 优化 2：`memobserve` 回退细分观测 + 稳态满槽基准 `memsteady.elf`

- **实现方案**：
  - 在 `struct mem_observation`（`kernel/include/proc/process.h`）与 `[memobserve]` 输出（`kernel/mm/vm.c`）中增加 `groups`、`already_mapped`、`insufficient_slots`、`block_unavailable` 四个按阶段可差分字段；
  - 在 `user/tests/guest/mem_perf.c` 新增 `MEM_PERF_CASE=7`（`memsteady.elf`）：先预热填满全部 32 槽，再分别测量 96 页稳态纯顺扫（`steady_scan`）与 80 页顺扫+热集交错访问（`steady_mix`）；
  - 在 `user/tests/host/mem_strategies.py` 与 `Makefile` 中接入 `steady_single` / `steady_batch` 交替对照及终端回退原因打印。
- **价值**：现场演示或回归日志中，能够直接看清某阶段为何触发或未触发成组换入（例如优化前 `稳态纯顺扫` 直接显示 `成组 0 次，回退 5 次(槽不足=5)`，优化后显示 `成组 3 次，回退 0 次`）。

---

### 优化 3：基于最早 `wake_time` 动态设置 CLINT `mtimecmp` 提前唤醒

- **原问题**：原 `kernel/arch/riscv/mtimer.S` 固定 10 ms（`100000` ticks）周期时钟，导致到期优先派发仍需等待当前后台进程的剩余时间片，前台 P95 额外唤醒延迟卡在 `9.1–9.4 ms`。
- **实现方案**：
  - `kernel/mm/vm.c` 的 `vm_init()` 映射 CLINT `mtimecmp` 单页（`0x02004000`）；
  - `kernel/proc/process.c` 新增 `arm_timer_deadline(slice_deadline, sleepers, allow_early_wake)`：在每次进入 `user_step()` 以及所有任务阻塞进入 `wfi` 前，将 `mtimecmp` 设为 `min(slice_deadline, earliest_wake)`（带 `100` ticks / `10 μs` 最小防活锁下界），并完整保留 `allow_early_wake = !early_wake` 防饥饿交替机制。
- **实测对照（`make test-wake-mixed TEST_REPEAT=3`）**：

| 后台负载 | 历史 P95 额外唤醒延迟（10 ms 固定周期） | 优化后 P95（3 轮中位数） | 后台工作量与边界说明 |
| --- | ---: | ---: | --- |
| `cpu`（CPU 循环） | `9.283 ms` | **`0.209 ms`**（−97.7%，max `0.333 ms`） | 中位数 `5,687,042`（较此前 `5,526,380` 未降反升），4 进程分配均匀 |
| `scan`（内存扫描） | `9.115 ms` | **`0.615 ms`**（−93.3%） | 叠加优化 1 后工作量升至 **`36,521`**（+13.8%），交换请求降至 `19,421`（−39.2%）；同步块 I/O 不可抢占阶段受宿主机抖动影响仍偶发 20–30 ms 尾部毛刺 |
| `write`（小文件写） | `9.389 ms` | **`0.536 ms`**（−94.3%，max `0.733 ms`） | 中位数 `3,856` |

- **已知边界**：当前仍为单核 QEMU 观测值；多周期睡眠者同时到期、每次唤醒带较重 CPU 计算以及硬实时上界尚未验证。

---

## 三、全套回归验证与复现命令

在 `try1@fe9bd1f` 上执行以下验证全部通过：

```bash
# 全套 6 组回归（启动冒烟、功能回归与换页、内存边界回归、进程调度、内存专项、文件系统、磁盘块设备）
make test TEST_REPEAT=2

# 三种后台负载下的混合唤醒对照
make test-wake-mixed TEST_REPEAT=3

# 单独复核内存专项（含 memphase.elf 与 memsteady.elf）
make test-mem TEST_REPEAT=3
```

---

## 四、五分钟答辩现场演示脚本建议

1. **0:00–1:00（可观测破题）**：运行 `explain counter.elf` 两次，展示 `headers_read: 5 → 0`、`cache_hits: 0 → 1`、`elf sectors_read: 4 → 4`、`result: 1 → 2`，证明内核能精确拆解 I/O 节省来源与执行真实性。
2. **1:00–3:30（核心主线：内存策略收益与代价同屏量化）**：
   - 运行 `memobserve-single memphase.elf` vs `memobserve memphase.elf`：展示顺扫省请求（`21 → 17`）、突跳多读 44 KiB 且 11 页转为 `wasted=11`、稳态 `jump` 阶段启用冷干净页回收后请求 `48 → 33`、8 页热集保持 0 缺页；
   - 运行 `memobserve-single memsteady.elf` vs `memobserve memsteady.elf`：展示 32/32 满槽后稳态顺扫读请求 `96 → 51`（−46.9%），成组 `3` 次、`0` 回退。
3. **3:30–5:00（辨识度收尾）**：运行 `make test-recovery` 展示 3 KiB 跨重启字节级选择性撤回（`checkpoint` / `unwrite` / 冲突原子拒绝 `-11` / CRC 损坏回退），并总结动态 `mtimecmp` 将周期唤醒 P95 从 ~9 ms 压至亚毫秒级。
