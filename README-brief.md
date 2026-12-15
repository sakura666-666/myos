# EastOS

> **赛事与赛道**：2026 年全国大学生计算机系统能力大赛华东区域赛操作系统原理赛道
> **项目名称**：EastOS
> **内容**　RV64GC 教学内核，支持成组换页、定时唤醒、双代恢复和双核用户态并行。

使用 `make test-contracts` 自动检查单核和双核。使用 `make run HARTS=2 DATA_DISK="$(mktemp -d)/east.img"` 启动独立双核演示，在监视器输入 `run contracts.elf`。正常结果为 37。

|改动|运行边界|
|---|---|
|中断等待|通过 PLIC 接收 VirtIO 完成通知，等待期间执行其他就绪任务的用户代码或进入 WFI。仍为 QD=1。|
|双核协作|hart 1 在独立栈上执行另一进程的用户代码，使用 CLINT 通知与自旋锁交接。内核服务由 hart 0 执行。|
|动态块缓存|64 组四路写穿，按需申请 4 KiB 页，容量上限 1 MiB，任务组结束时归还。|
|进程|fork 复制数据与私有地址空间，dup 与 fork 共享文件偏移，exec 分阶段替换镜像，失败保留原进程。|
|内存|匿名 mmap 最多 512 KiB，支持部分 munmap。栈从 4 KiB 逐页增至 64 KiB。原有 128 KiB 驻留预算仅计可换页数据段。|

[查看系统调用、资源上限和验收步骤](README.md#运行实验版)。[本轮实测](tests/upgrade-results.md)单列，以下历史性能数字保留原测量条件。

---

## 一、系统定位

EastOS 从零构建在 QEMU `virt`（单核 RV64GC、128 MiB RAM、10 MHz 时基、`-bios none`）之上，核心围绕两件事展开：

1. **在显式资源约束下优化内核关键路径**：不靠堆硬件核数或异步队列，核心采用贯通物理分配、换页、装载与存储的 **“4 KiB + 64 KiB”异构双粒度设计**，搭配动态 `mtimecmp` 调度与 4 KiB 按需文件区，治理同步 I/O 往返、单核唤醒排队和受限磁盘空间。
2. **让每项策略“报得出收益，也算得清代价”**：通过串口监视器内置的 **`explain`**、**`memobserve`** 等低扰动可观测命令，把缓存命中、扇区读取、预读收益与淘汰浪费直接显示在一次真实运行中；**实测无净收益或破坏稳定性的候选方案一律证伪淘汰并公开留档**。

**系统边界**　默认单核，可选择双核。尚不支持通用 SMP 内核并行、深队列块 I/O、动态链接、硬链接、符号链接与文件映射。

---

## 二、四大核心子系统

### 1. 内存管理：**4 KiB + 64 KiB 异构双粒度设计**（[`kernel/mm/`](kernel/mm/)）
- **为什么是“4 KiB + 64 KiB”而不是纯 4 KiB 或纯 64 KiB 大页？**
  在每进程仅 32 槽（128 KiB）+ 同步 `QD=1` 块设备的约束下，纯 4 KiB 逐页换入在顺扫时会产生密集的同步请求往返，而纯 64 KiB 大页每进程只能装 2 页，极易因稀疏访问抖动和浪费。EastOS 将**传输/清零粒度与映射/回收粒度解耦**：
  - **物理分配双层位图（`page.c`）**：同一物理内存池同时支持 **4 KiB 单页**与 **64 KiB（16 页对齐）连续块**分配，成组换入后通过 `page_split_block` 零拷贝拆分为 16 个独立 4 KiB 页框。
  - **64 KiB 粗粒度读入 + 4 KiB 细粒度映射与 Clock 回收（`vm.c`）**：连续 4 次向前缺页且落于 16 页边界时，申请 64 KiB 块发出**单次 64 KiB 交换读**，随后建立 16 条独立 4 KiB Sv39 叶子页表项且**不预置 `PTE_A`**；未用预读页保持 `!(PTE_A | PTE_D)`，在后续压力下逐页无写回优先淘汰；32 槽满后仅回收冷干净页补足 16 槽，绝不驱逐热集或触发批量脏写回。
  - **64 KiB 装载期 BSS 批量清零（`diskelf.c`）**：装载前按 64 KiB 整块清零交换后备区（`swap_zero_range`，请求 **1,536 → 12 次**，`memseq.elf` 端到端 **443.65 → 85.87 ms，−80.6%**），配合 EOF 空读零调页（消除 160 次无谓换页）。
- **收益与代价**：稳态满槽 96 页顺扫交换读请求 **96 → 51 次（−46.9%）**；相邻 32 页提速 **−33.8%**；若预读后立刻跳读，多读的 44–60 KiB 及未用淘汰页数由 `memobserve` / `memobserve-single` 如实记账。

```mermaid
flowchart TD
    Fault["用户数据缺页"] -->|"异常进入内核"| Decide
    Swap[("进程交换区<br/>VirtIO 数据盘")]

    subgraph Kernel["S-mode 换入路径 · vm.c"]
        Decide["resolve_data_fault<br/>检查顺序访问与组边界"]
        Group["read_page_group<br/>准备 16 个驻留槽"]
        Single["data_page<br/>只恢复缺页"]
        Decide -->|"成组候选"| Group
        Decide -->|"单页或成组回退"| Single
    end

    Swap -->|"一次 64 KiB 读"| Group
    Swap -->|"一次 4 KiB 读"| Single
    Group -->|"连续块拆为 16 个页框"| PTE["Sv39 叶子页表<br/>每条映射 4 KiB"]
    Single -->|"1 个页框"| PTE
    PTE -->|"按页检查访问位、脏位"| Clock["Clock 逐页回收"]
```

在 `memsteady.elf` 的 `steady_scan` 阶段，3 次成组读覆盖了随后访问的 45 个邻页，交换读从 96 次减至 51 次，回收粒度仍为 4 KiB。[换入实现](kernel/mm/vm.c) · [稳态对照测试](tests/host/mem_strategies.py) · [完整报告（见 §4.1 实测收益）](README.md)

### 2. 进程调度（[`kernel/proc/`](kernel/proc/)）
- **进程模型**：支持最多 8 个并发进程槽、`spawn`/`wait`/`exit`/`yield`/`sleep`/`getpid`，退出时由 `release_task` 严格回收物理页、交换槽与未关闭的文件句柄。
- **到期优先轮转 + 动态 `mtimecmp` 提前唤醒**：轮转派发前优先借位运行已到期的睡眠任务，同时**保留被借位普通任务的游标位置**并通过 `allow_early_wake` 禁止连续插队防饿死；S-mode 直接编程 CLINT `mtimecmp` 将下一次硬件中断精确设为 `min(10 ms 时间片终点, 最早睡眠到期时刻)`。
- **实测表现**：在 CPU 计算、64 页换页扫描、64 B 小文件写三种后台干扰下，前台 `sleep(1 ms)` 的 P95 额外唤醒延迟从固定 10 ms 节拍的 **9.1–9.4 ms 降至 0.209–0.615 ms（−93% 至 −98%）**，且后台吞吐不降。

### 3. 磁盘系统与 `explain` 运行时可观测显示（[`kernel/drivers/block/`](kernel/drivers/block/) · [`kernel/loader/diskelf.c`](kernel/loader/diskelf.c)）
- **双盘中断等待 VirtIO 驱动**：基于现代 `virtio-mmio` 分离队列实现只读启动盘（`boot.tar`）与可写数据盘（`east-data.img`）同步传输（`QD=1`），统一支持 512 B、1 KiB、**4 KiB 整页（`data_transfer_page`，文件块与换页共用）**与 **64 KiB 整块（`swap_read_block` / `swap_zero_range`）**多粒度请求。
- **`explain` 实时显示设计（用一次真实执行证明缓存收益与正确性）**：
  - 针对只读启动卷实现单条目已校验 USTAR 目录缓存，7 子进程批量创建耗时 **−64.7%**（`spawn` **−67.7%**）；
  - 监视器内置 **`explain <file.elf>`** 命令，在真实装载并执行带持久化副作用的程序期间挂载内核 `loader_counts`，退出后直接打印两层账目——**不跳过 ELF 校验与装载，只省去归档头扫盘**：
    ```text
    eastos> explain counter.elf   # 首次冷启动：扫 5 个归档头，装载 4 扇区，持久化计数 = 1
    [explain] program=counter.elf result=1
    [archive] lookups=1 cache_hits=0 headers_read=5
    [elf] sectors_read=4 images_loaded=1
    eastos> explain counter.elf   # 二次热命中：cache_hits=1、headers_read=0，仍真实装载执行且计数递增为 2
    [explain] program=counter.elf result=2
    [archive] lookups=1 cache_hits=1 headers_read=0
    [elf] sectors_read=4 images_loaded=1
    ```
  - 配套 **`memobserve` / `memobserve-single`**（同内核原地切换成组/单页，内存数组缓冲退出后再输出，避免串口污染计时），与 `explain` 共同构成 EastOS 的现场可观测体系。
- **四重防误写裸盘压测**：裸盘基准强制使用带扇区 `65535` 签名（`EASTOS-DISKBENCH-SCRATCH-V1`）的 64 MiB 临时镜像，I/O 锁定在后半盘 `[65536, 131072)`，绝不触碰日常数据盘或宿主设备。

### 4. 文件管理系统（[`kernel/fs/ramfs.c`](kernel/fs/ramfs.c)）
- **动态容量与 4 KiB 块布局**：整体规划在交换区之后（扇区 `16512` 至设备末尾），超级块双份 CRC32、inode 表按容量折算（上限 2,048 项 = 1 MiB）、**4 KiB 块按需分配**（单文件最多 56 段 extent，顺序追加仅占 1 段），搭配按需分配的写穿缓存，上限为 **1 MiB（256 行 × 4 KiB）**。3 GiB 空盘可用 **3,061 MiB**（实写 2,080 MiB 重启逐字节校验通过）。
- **多级目录与完整文件 ABI**：统一后端无路径特判，支持 `mkdir` / `dirlist` / `rename`（O(1) 跨目录移动与防环） / `unlink`（打开中删除延迟回收） / `seek`（64 位偏移与全零稀疏空洞） / `O_APPEND` / `O_TRUNC` / `O_EXCL`，每进程 16 句柄，退出自动关闭回收。
- **写时复制、挂载防破坏与掉电恢复**：采用“新块先写 → 非活动 inode Bank 发布”的 CoW + 双 Bank CRC32 机制；空闲位图不落盘，挂载时按 inode 重建。**仅双超级块全零才自动格式化**，单坏自动回退，双坏与旧格式一律拒绝挂载且不写盘；通过 `SIGKILL` 强杀掉电（2 MiB 已关闭文件零损坏）与 4 MiB + 换页并发验收。
- **3 KiB 选择性撤回**：扇区 `96..101`（全盘共享 2 个恢复槽，共 3 KiB）支持 `checkpoint` / `restore` / `recoveras` / `unwrite`，可跨重启对 `≤ 1 KiB` 根目录文件做字节级三方合并撤回，保留其他偏移上的后续编辑，任一字节冲突则整次原子拒绝（`-EAGAIN`）。

---

## 三、三版本核心对比：`main` vs `try1`（当前主线） vs `perf/adaptive-mlfq`

为验证当前主线方案最优，仓库在统一 QEMU 环境下实测对比了原始基线 `main`（`07b726e` / 对照桩 `04c47ec`）、当前主线 **`try1`（`14558d4`）**，以及包含可选自适应换入（`ADAPTIVE=1`）与三层反馈队列（`MLFQ=1`）的实验分支 `perf/adaptive-mlfq`（`2c230d5`）。完整数据见 **[`benchmark/README.md`](benchmark/README.md)**，候选分支源码留档见 **[`benchmark/adaptive-mlfq-code.md`](benchmark/adaptive-mlfq-code.md)**。

| 对比维度 | `main`（原始基线） | **`try1`（当前推荐主线）** | `perf/adaptive-mlfq`（开启 `ADAPTIVE=1 MLFQ=1`） | 结论 |
| --- | --- | --- | --- | --- |
| **进程批量创建**（`proc_batch7`，越低越好） | 170.40 ms | **74.78 ms**（比 `main` 快 **56.1%**） | 82.20 ms（比 `try1` 慢 9.9%） | **`try1` 胜**（10/10 项进程指标全胜 MLFQ） |
| **纯计算吞吐**（`proc_cpu`，越低越好） | 220.23 ms | **180.63 ms**（比 `main` 快 **18.0%**） | 189.09 ms（比 `try1` 慢 4.7%） | **`try1` 胜** |
| **文件写入 / 创建**（`fs_write` / `fs_create`） | 805.32 ms / 527 ops/s<br/>（写死 16 槽 × 1 KiB） | **645.19 ms / 1,318 ops/s**<br/>（4 KiB 多级目录 + 3 GiB + CRC32） | 680.03 ms / 1,108 ops/s | **`try1` 胜**（写快 19.9%、创建 **2.5×**） |
| **随机种子换入**（长段 `41843`，5 轮中位） | —（3 槽预算不同） | **590 请求 / 242.83 ms**（固定成组） | 706 请求 / 273.17 ms（多发 **+19.7%** 请求） | **`try1` 胜**（比自适应快 11.1%） |
| **随机种子调度**（3 组后台最长等待中位） | — | **21.1 / 41.7 / 51.9 ms**（到期优先 RR） | 41.5 / 61.6 / 81.9 ms（恶化 **+47.8%–96.5%**） | **`try1` 胜**（前台更稳、后台不饿死） |
| **多进程混跑回归**（`membmix` 5 轮通过率） | 不支持 | **5/5（100%）** | 仅 MLFQ **2/5**；组合 **1/5** | **`try1` 胜**（MLFQ 压制扫描进程致回归失败） |
| **完整文件系统与掉电防破坏** | ❌ 无 | **✅ 3 GiB / 8 扩展 ABI / 防破坏 / SIGKILL 零损** | ❌ 缺第 2–3 关完整文件 ABI | **`try1` 胜** |

> **选型结论**：在单核同步 `QD=1` 约束下，**“固定 64 KiB 成组换入（含稳态冷干净页回收）+ 动态 `mtimecmp` 到期优先轮转 + 动态 4 KiB 多级目录文件系统”** 的 `try1` 方案在性能、尾延迟公平性、功能完整性与回归稳定性上全面领先，故明确拒绝将 `perf/adaptive-mlfq` 合入主内核。

---

## 四、快速构建与文档导览

环境依赖：Ubuntu Linux、GNU Make、64 位 RISC-V 交叉 GCC（`riscv64-linux-gnu-gcc` 或 `riscv64-unknown-elf-gcc`）、`qemu-system-riscv64`、Python 3。

```sh
sh tests/check-env.sh           # 检查编译与 QEMU 环境
make                            # 编译 build/kernel.elf 与启动归档 build/boot.tar
make test TEST_REPEAT=2         # 运行全套 6 阶段功能回归与性能测试（仅终端输出，不写 CSV/HTML）
make test-fsops                 # 单独运行多级目录与 8 项扩展文件 ABI 验收
make run DATA_DISK="$(mktemp)"  # 启动交互式内核监视器（可试 explain / memobserve / unwrite）
```

| 目录 / 文档 | 说明 |
| --- | --- |
| [`kernel/`](kernel/) | 内核源码：`boot/`、`arch/riscv/`、`mm/`、`proc/`、`fs/`、`loader/`、`drivers/`、`console/`、`include/` |
| [`user/`](user/) | 用户态基础程序（`shell.S`、`hello.S`、`revision.S`）与链接脚本 |
| [`tests/`](tests/) | **[统一测试手册](tests/README.md)**、独立测试规则 [`tests/tests.mk`](tests/tests.mk)、来宾负载 `guest/` 与宿主机驱动 `host/` |
| [`benchmark/`](benchmark/) | **[三版本综合基准报告](benchmark/README.md)**（含 75 次固定随机种子复测）与 **[`perf/adaptive-mlfq` 完整代码留档](benchmark/adaptive-mlfq-code.md)** |
| [`Makefile`](Makefile) | 核心内核与 `boot.tar` 构建入口，通过 `include tests/tests.mk` 引入全部测试目标 |
