# EastOS 测试与基准实验手册

本手册按开发者实际执行测试、下钻单模块瓶颈、解读终端统计汇总以及开展跨分支 A/B 对照的顺序组织，统一覆盖 EastOS 的功能回归、边界正确性检验、四大子系统性能专项与多版本横向比较工具。三版本最新对照结果另见 **[`benchmark/README.md`](../benchmark/README.md)**。

## 实验版回归

[本轮验证记录](upgrade-results.md)包含同配置文件速率与唤醒延迟对照。另设 `make test-limits`，单独运行 [limits.c](guest/limits.c)。它在临时启动盘中追加测试程序，用单核和双核检查子进程槽耗尽与逆序等待、128 页匿名区耗尽、跨界解除映射、子进程访问空洞与栈保护区、16 个共享文件描述符及删除后的末次关闭。该专项独立于六阶段全量测试。

```bash
make -j4 all
make test-contracts
make test-limits
make test TEST_REPEAT=2
make test-wake-mixed TEST_REPEAT=2
```

`test-contracts` 已接入全量测试第一阶段。脚本 [contracts.py](host/contracts.py) 在 128 MiB 的 virt 机器上分别使用一个和两个 hart，每次启动创建独立的临时 16 MiB 数据盘。按顺序运行 contracts、fsseek、fschunk、contracts。测试程序会写文件，勿对生产数据盘手工运行。

- [contracts.c](guest/contracts.c) 检查递归栈增长、映射空洞、释放后清零、跨页读入、fork 隔离、父 PID、共享偏移、exec 成败和重复 wait。写 40 页数据触发成组换入及脏页写回，再连续写读 270 个文件块验证超过缓存容量后的内容。
- [fs_seek.c](guest/fs_seek.c) 连续十次启动不存在的程序后装满七个子槽，核对返回状态、文件名长度、用户指针、64 位 seek 边界和删除语义。[fs_chunk.c](guest/fs_chunk.c) 用 512 B 步长验证 1 MiB 文件。
- 验收检查完成标记、退出码 37、PLIC 中断、WFI、缓存页归还与淘汰。单核要求 I/O 等待期间出现其他任务的执行记录，双核要求实际发生辅助核交接。计数随运行变化，不设固定速度门槛。
- 六阶段全量其余套件仍使用原有单核配置。恢复、强杀和定时混合负载可分别通过 `make test-recovery`、`make test-fs-power`、`make test-wake-mixed TEST_REPEAT=2` 复查。强杀 QEMU 无法证明真实硬件掉电可靠性。

---

## 目录

- [一、测试架构、统一契约与命令速查](#一测试架构统一契约与命令速查)
- [二、先验正确性：阶段 `[1/6]` 与 `[2/6]` 功能及边界回归](#二先验正确性阶段-16-与-26-功能及边界回归)
  - [2.1 阶段 `[1/6]`：启动冒烟、换页不变量、装载解释与跨重启恢复](#21-阶段-16启动冒烟换页不变量装载解释与跨重启恢复)
  - [2.2 阶段 `[2/6]`：五项内存正确性与资源回收边界回归](#22-阶段-26五项内存正确性与资源回收边界回归)
- [三、进程与调度性能专项（阶段 `[3/6]`，`make test-sched`）](#三进程与调度性能专项阶段-36make-test-sched)
- [四、内存管理与换页策略专项（阶段 `[4/6]`，`make test-mem`）](#四内存管理与换页策略专项阶段-46make-test-mem)
- [五、文件系统性能与本地并发专项（阶段 `[5/6]`，`make test-fs`）](#五文件系统性能与本地并发专项阶段-56make-test-fs)
- [六、VirtIO 磁盘块设备性能专项（阶段 `[6/6]`，`make test-disk`）](#六virtio-磁盘块设备性能专项阶段-66make-test-disk)
- [七、跨分支／多版本同负载横向对照（`make test-compare-all`）](#七跨分支多版本同负载横向对照make-test-compare-all)
- [八、统一统计口径、排错清单与扩充规范](#八统一统计口径排错清单与扩充规范)

---

## 一、测试架构、统一契约与命令速查

### 1.1 目录职责划分

测试代码与内核生产逻辑严格解耦，按运行位置划分为四部分：

- [`tests/guest/`](guest/)：在 EastOS 来宾环境中执行的测试负载源码。绝大多数编译为独立用户态 ELF 并打入只读启动归档 `build/boot.tar`；`workers.inc` 为内嵌自检工作例程，由 `user/hello.S` 包含。
- [`tests/host/`](host/)：在 Linux 宿主机上运行的 Python 3 测试驱动（公共会话层为 [`host/qemu_session.py`](host/qemu_session.py)，采用后台读取线程兼容 Linux/Windows）。负责创建一次性临时磁盘、拉起 QEMU、通过串口发送监视器命令、校验输出与不变量，并在终端实时输出逐轮与跨轮中位数汇总。测试构建与 `make test*` 编排规则独立定义在 [`tests/tests.mk`](tests.mk)。
- [`kernel/debug/selftest.c`](../kernel/debug/selftest.c)：开机启动期或监视器 `test` 命令触发的内核态快速自检（物理页分配复用、用户陷入与抢占轮转；已与用户磁盘存储解耦，不占用文件系统槽位）。
- 历史 benchmark 归档目录已清理，且所有 `tests/host/*.py` 驱动仅在终端实时输出逐轮与跨轮汇总，不再自动向磁盘生成 CSV/HTML benchmark 文件。

### 1.2 统一实验平台与磁盘隔离契约

常规性能测试采用下列配置。`test-contracts` 额外启动双核实例，每个实例连续运行四条命令。跨重启专项在同一用例内复用该用例的独立数据盘。

- **虚拟机配置**：`qemu-system-riscv64 -machine virt -m 128M -smp 1 -bios none -display none -serial stdio -monitor none -no-reboot`，来宾硬件时钟频率为 **10 MHz（`1 tick = 0.1 μs`）**。
- **状态完全隔离**：每个独立测试会话冷启动 QEMU。启动卷 `build/boot.tar` 以 `readonly=on` 挂载；可写数据盘由宿主机在临时目录新建空白镜像（常规测试为 **16 MiB**，裸盘专项为带专用签名的 **64 MiB**，均启用 `format=raw,cache=writethrough`），**绝不读写日常 `make run` 使用的 `build/east-data.img`，更不接触宿主机真实块设备**。
- **先校验后收录**：只有当来宾退出码（通常约定 `37` 为通过）、回读数据内容、资源账目不变量以及 QEMU `halt` 零退出码全部校验通过时，当前样本才会计入终端汇总统计；任何环节失败立即以非零码报错中止该用例。

### 1.3 常用测试命令速查（按日常开发流排序）

在装有 64 位 RISC-V 交叉 GCC、`qemu-system-riscv64`、GNU Make 和 Python 3 的仓库根目录执行：

| 开发阶段 | 执行命令 | 覆盖范围与主要产物 |
| --- | --- | --- |
| 双核与资源回收 | `make test-contracts` | 两种 hart 配置，分别打印交接、I/O 调度和缓存淘汰计数 |
| **1. 环境核对** | `sh tests/check-env.sh` 或 `make check-tools` | 只读检查交叉编译器、QEMU、Make、Python 3 与可选 `gdb-multiarch`，不改动系统环境 |
| **2. 快速全套冒烟回归** | `make test TEST_REPEAT=2` | 跑通全部 `[1/6]`–`[6/6]` 六大阶段（性能套件缩为 2 轮），仅终端输出汇总，不生成 CSV/HTML 文件 |
| **3. 标准全套测试** | `make test`（默认 `TEST_REPEAT=5`） | 完整执行功能回归、5 项内存边界回归及四大性能专项（每项 5 轮），全部通过才输出 `[全套通过]` |
| **4. 功能与文件系统专项单跑** | `make test-explain`<br/>`make test-recovery`<br/>`make test-fsops`<br/>`make test-fs-robust`<br/>`make test-fs-power` | 单独验证程序装载 `explain`、3 KiB 跨重启恢复区、第 2 关多级目录/文件 ABI、第 3 关挂载防破坏，或 `SIGKILL` 掉电与换页并发 |
| **5. 子系统性能单跑** | `make test-sched TEST_REPEAT=5`<br/>`make test-mem TEST_REPEAT=5`<br/>`make test-fs TEST_REPEAT=5`<br/>`make test-disk TEST_REPEAT=5` | 仅运行对应子系统的性能专项并在终端输出逐轮与跨轮汇总（注：`make test-mem` 不含阶段 `[2/6]` 的五项内存正确性回归） |
| **6. 混合干扰唤醒专项** | `make test-wake-mixed TEST_REPEAT=6` | 测量同一周期睡眠任务在 CPU、换页扫描、小文件写三种后台负载 6 种排列下的唤醒延迟分布 |
| **7. 跨版本通用对比** | `make test-compare-all TEST_REPEAT=5` | 在隔离目录 `build-compare/` 编译并运行支持 `main`/`try1`/`try2` 横向比较的通用负载 |

**`make test` 的失败不遮蔽原则**：总入口串联 `[1/6]` 至 `[6/6]` 六个阶段。单个阶段失败会记录非零退出状态，但**不会立即中止后续阶段**，以便一次运行暴露所有子系统的诊断信息，最后统一打印 `[全套失败]` 并返回非零码（阶段 `[1/6]` 内部则要求基础回归全部通过后才进入隔离换页性能基准）。

---

## 二、先验正确性：阶段 `[1/6]` 与 `[2/6]` 功能及边界回归

讨论任何性能数字之前，必须先确认内核在跨重启持久化、异常输入拒绝、页置换数据完整性及资源回收上完全正确。

### 2.1 阶段 `[1/6]`：启动冒烟、换页不变量、装载解释与跨重启恢复

本阶段依次调用三个宿主机驱动：

1. **启动、功能与换页计数回归（[`host/smoke.py`](host/smoke.py)，带 `--performance`）**
   - **独立冒烟**：验证 QEMU 正常引导至 `eastos>`、`info` 汇报特性（`paging=Sv39; user=ELF; scheduler=round-robin; replacement=Clock; filesystem=disk`）以及 `halt` 正常关机。
   - **双轮跨重启回归**：在同一张 16 MiB 临时数据盘上连续开机两次。验证 `diskhello.elf` 装载输出与返回值 `7`、`missing.elf` 与损坏 ELF 的错误码拒绝、`shell.elf` 用户态交互、`counter.elf` 跨重启持久化计数从 `1` 变为 `2`，以及多进程混合换页 `memory.elf` 与 192 页连续换页 `memseq.elf` 返回 `37`。
   - **换页计数恒等式校验**：不把某次特定页数写死，而是严格断言无 I/O 错误时满足：
     - `swap_requests == page_ins + dirty_outs - 15 * groups`
     - `group_fallbacks == already_mapped + insufficient_slots + block_unavailable + group_read_errors`
   - **隔离换页基准**：回归通过后，对 `memory.elf` 与 `memseq.elf` 分别新建空白临时盘重复 `--repeat` 轮（要求 `--repeat >= 2`），汇报耗时、每次缺页平均交换请求数与成组成功率。
2. **程序启动 I/O 现场解释（[`host/explain.py`](host/explain.py)，单跑 `make test-explain`）**
   - 先执行 `run sctiny.elf` 冲刷单条目目录缓存（且确认普通 `run` 不打印 `[explain]`），随后依次对 `diskhello.elf`（冷启动 → 热命中）、`missing.elf`（扫完整个归档返回 `-2`）、`diskhello.elf`（未命中缓存被失败查询保持或重扫校验）及两次 `counter.elf` 执行 `explain`。
   - 断言缓存命中时 `headers_read == 0`、未命中时 `headers_read > 0`，装载成功时 `sectors_read > 0` 且 `counter.elf` 返回值真实从 `1` 递增到 `2`。
3. **跨重启文件恢复与损坏回退（[`host/recovery.py`](host/recovery.py)，单跑 `make test-recovery`）**
   - 配合用户程序 [`user/revision.S`](../user/revision.S) 在多张派生临时盘上反复开机、关机，并由宿主机直接按新格式磁盘结构解码超级块（扇区 `16512..16513`）→ inode 双 Bank → extent → 4 KiB 数据块，逐字节核对全部 1,024 B：
     - `checkpoint /draft` 前后的三次递增修改（建立 1,024 B 初值 → 修改偏移 `17` 与 `770` → 修改偏移 `513`）；
     - 重启后 `unwrite /draft` 精确撤回偏移 `17`、`770` 并保留偏移 `513`，且再次 `unwrite` 幂等返回 `0`；
     - 在冲突镜像上先把偏移 `770` 改为第三种值，验证 `unwrite` 返回 `-11`（`-K_EAGAIN`）且偏移 `17` 未被半途改写；
     - 验证 `recoveras /draft /copy` 无损另存、目标已存在返回 `-17`（`-K_EEXIST`）、`restore /draft` 整文件回滚；
     - 重启后创建其他文件再破坏最新 inode，核对旧代数据未被复用，并检查覆盖旧 Bank 后旧块能再次分配；
     - 使用 `fsgap.elf` 检查回退后的同块及跨块空洞补零，另测 31 字节根目录文件名的跨重启恢复与前缀拒绝；
     - 在关机后直接篡改恢复区单个槽或双槽扇区、以及篡改活动文件单个或两个 Bank 的头部，验证单副本损坏自动回退、双副本全坏拒绝恢复且不误伤同盘其他健康文件。
   - **补充工具——跨内核升级持久化兼容检查**：当修改了文件系统提交路径时，可运行 `python3 tests/host/fs_reboot_compat.py <旧内核.elf> <新内核.elf>`，在正反两个升级方向验证前一个内核写入的持久化数据能否被另一个内核正常挂载并递增。

### 2.2 阶段 `[2/6]`：五项内存正确性与资源回收边界回归

由 [`host/mem_regress.py`](host/mem_regress.py) 驱动（来宾源码位于 [`guest/read_paging.c`](guest/read_paging.c) 与 [`guest/memreg.c`](guest/memreg.c)）。本套件固定运行一次，不随 `TEST_REPEAT` 重复，专门捕捉只摸每页单字的微基准难以发现的整页数据损坏、伪脏页与资源泄漏：

| 序号 | 用例名与执行命令 | 触发边界 | 通过判定标准 |
| --- | --- | --- | --- |
| 1 | **空读零换页**<br/>`run eofprobe.elf` | 用 96 个尚未建立映射的用户数据页作为 `read` 缓冲区读取空文件（EOF） | 返回 `37`，且 `[paging]` 中 `faults`、`page_ins`、`dirty_outs`、`swap_requests` **四项全为 0** |
| 2 | **短读写脏与驱逐**<br/>`memobserve readback.elf` | 将文件中 1 个字节读入目标页末尾，随后访问大量其他页迫使该页被 Clock 换出，再重新读回 | 通过 `SYS_MEM_RESIDENCY` 确认发生过失驻驱逐，换回后该字节与页内其余字节完全一致，返回 `37` |
| 3 | **整页全量内容**<br/>`memobserve memory-full.elf` | 对 96 个 4 KiB 页（驻留上限的 3 倍）**逐机器字**写入由页号与页内偏移决定的唯一值，确认首尾换出后正反向各扫一遍 | 全部 `96 × 512` 个 64 位字正反向校验无一差错；若失败则精确报告阶段、页号、页内字节偏移与期望/实际值 |
| 4 | **脏页二次改写**<br/>`memobserve memory-dirty.elf` | 同一目标页写入版本 A → 施压确认已换出至交换区 → 读回校验 A 并覆写为版本 B → 再次施压确认换出 → 读回校验 B | 两代数据均经 `SYS_MEM_RESIDENCY` 核实确实离开过内存驻留集（排除仅命中内存旧副本的假通过），逐字核对通过 |
| 5 | **进程退出回收**<br/>`memreclaim` | 在**同一次 QEMU 启动**中连续 4 次创建、运行有实际数据缺页的进程并等待退出 | 4 次退出码均为 `37` 且每次 `faults > 0`；每次结束后系统空闲物理页数（`free_after`）与交换区占用进程槽位掩码计数（`slots_after`）均严格回到初始基线 |

---

## 三、进程与调度性能专项（阶段 `[3/6]`，`make test-sched`）

### 3.1 运行方式与单用例排查

```sh
make test-sched TEST_REPEAT=5                                  # 完整运行（原调度微基准 + 四组进程专项）
python3 tests/host/sched_bench.py --repeat 2              # 仅跑同批 CPU / 阻塞四指标微基准（--repeat 至少为 2）
python3 tests/host/proc_bench.py --case lifecycle --repeat 1  # 仅跑单组进程专项（lifecycle|pressure|yield|steady）
```

每轮由两部分组成：`sched_bench.py` 启动 2 次 QEMU（`cpu` 与 `blocking`）；`proc_bench.py` 启动 4 次 QEMU（奇数轮正序、偶数轮倒序），默认 5 轮共 **30 次独立 QEMU 启动**，逐轮与跨轮中位数摘要直接输出至终端。

### 3.2 问题导向选型指南

| 你想定位的问题 | 应查看的用例与指标 | 切忌误读 |
| --- | --- | --- |
| 并发子进程变多时，慢在 ELF 装载还是就绪队列排队？ | `lifecycle` 的 1 / 3 / 7 子进程三档：并排对比 `spawn` 延迟与 `READY→dispatch` 等待 | 不要只看整批平均墙钟耗时 |
| 显式 `yield` 与 10 ms 时间片抢占真正换人要花多久？ | `yield` 用例的跨 PID 切换延迟、`steady` 用例的 `timer` 跨 PID 切换延迟 | 不要把 `yield` 系统调用触发总次数当成跨进程上下文切换次数 |
| 8 个进程槽被打满后内核能否无泄漏恢复？ | `pressure` 用例：窗口 111 满槽拒绝 → 窗口 112 回收排空 → 窗口 113 重建成功及空闲页复原 | 未调用 `wait` 前已退出的僵尸进程仍合法占槽，不能要求超限时 7 个子进程都仍在运行 |
| 连续运行多批重计算任务是否存在调度退化或派发偏斜？ | `steady` 用例同一 QEMU 内连续 8 个窗口（131–138）的耗时、就绪 P99 与派发次数 Jain 指数 | Jain 指数衡量的是**派发次数**接近度，子进程逐个创建退出时它不等同于精确 CPU 时间份额 |

### 3.3 各用例负载设计与计时口径

1. **同批四指标微基准（`sched_bench.py`）**：4 个初始任务装载完毕后在同一时刻 `t₀` 同时置为 `READY`。设首次派发为 `t₁`、退出为 `t₂`，分别报告**首次响应时间**（`t₁ − t₀`）、**累计就绪等待**（每次进入 `READY` 到下次派发的等待之和，扣除主动睡眠阻塞时长）、**周转时间**（`t₂ − t₀`）与**完成吞吐量**（`4 / 全部完成窗口秒数`）。
2. **生命周期三档（`lifecycle`，窗口 101/102/103）**：单次启动内依次以每批 1、3、7 个最小子进程各跑 8 批（「连续 `spawn` 一批 → 逐个 `wait` 全部回收」），全程共成功创建并回收 `8 + 24 + 56 = 88` 个子进程（峰值占槽含父进程分别为 2、4、8）。
3. **满槽压力与恢复（`pressure`，窗口 111/112/113）**：父进程先创建 7 个计算子进程暂不 `wait`（占满 8 槽），再连续 `spawn` 4 次验证全部返回 `-K_ENOMEM`；随后在窗口 112 回收全部 7 个子进程，并在窗口 113 连续两次创建、让出并回收新子进程，核对物理空闲页完全回到初始值。
4. **主动让出（`yield`，窗口 121）**：7 个子进程各调用 `SYS_YIELD` 128 次（共 896 次触发）。内核分别统计**触发事件数**与真正切换到另一进程的**跨 PID 切换数**（仅后者计入切换延迟直方图）。
5. **持续 CPU 八窗口（`steady`，窗口 131–138）**：不重启 QEMU，连续 8 批各创建并回收 7 个执行 4,000 万次固定迭代的工作进程，逐窗比对总耗时、就绪等待均值/P99、时间片跨 PID 切换速率及派发次数 Jain 指数 $\frac{(\sum x_i)^2}{n \sum x_i^2}$。

**补充：周期睡眠唤醒与后台干扰专项**

- **单内核多后台干扰测试**：`make test-wake-mixed TEST_REPEAT=6` 运行 [`host/wake_mixed.py`](host/wake_mixed.py)。前台 `wakeprobe.elf` 连续测量 20 次 `sleep(1 ms)` 往返时间减 1 ms 的额外唤醒延迟，4 个后台子进程共享 2 秒来宾服务窗口，自动轮换 **CPU 循环（`wakecpu.elf`）、64 页换页扫描（`wakescan.elf`）、64 B 小文件同步覆盖写（`wakewrite.elf`）** 三种后台的全部 6 种排列顺序，在终端汇报每轮 P95（20 个样本升序第 19 个）、最大值、后台完成量与交换请求数。
- **双内核调度器 A/B 对照**：需要对比两个历史提交的调度器时，在确保两者共用字节一致的 `boot.tar` 后运行：
  ```sh
  python3 tests/host/wakeup.py --rr <旧内核.elf> --candidate <新内核.elf> --rounds 6
  ```

---

## 四、内存管理与换页策略专项（阶段 `[4/6]`，`make test-mem`）

`make test-mem` 串联运行两个独立驱动：**基础微基准 `mem_bench.py`**（测分配器水位延迟与缺页处理开销）和**策略对照 `mem_strategies.py`**（测热页保护、64 KiB 成组换入的收益与预读浪费、三阶段模式切换、稳态满槽冷干净页回收及多进程驻留隔离）。默认 5 轮合计 **70 次独立 QEMU 启动**（基础 15 次 + 策略 55 次）。

### 4.1 基础性能微基准（[`host/mem_bench.py`](host/mem_bench.py)）

可单跑某一用例：`python3 tests/host/mem_bench.py --case <alloc|mixed|sequential> --repeat 1`。五轮在奇数轮按 `alloc → mixed → sequential`、偶数轮按 `sequential → mixed → alloc` 交替执行，终端逐轮汇报详细统计并在末尾输出跨轮中位数：

- **用例 A：物理页分配与释放（`alloc`）**：记录本次启动初始空闲页数 `B`，依次建立 `0%`、`25%`、`50%`、`75%` 四档水位（额外持有 `floor(B × p / 100)` 页）。每档执行 `16 批 × 16 页` 申请与归还（各 256 个样本，含内核原有的页清零与释放填充），另采集 256 次连续读时钟差值 `clock` 作为计时分辨率参照（未从分配延迟中硬扣）。结束时断言全部压力页归还、空闲页严格等于 `B`。
- **用例 B：多进程混合访问（`mixed`，`memory.elf`）**：父子共 3 个进程各访问 64 个数据页（256 KiB，为每进程 32 页/128 KiB 驻留预算的 2 倍）。PID 1、PID 2 顺序访问，PID 3 按 `(i × 17) mod 64` 跨页步进访问，写完主动睡眠后按原序逐页校验进程私有数据并返回 `37`。
- **用例 C：单进程大工作集顺序访问（`sequential`，`memseq.elf`）**：单进程对 192 个 4 KiB 页（768 KiB，驻留预算的 6 倍）顺序写一遍再完整顺序读回校验两遍（共 192 次写触碰 + 384 次读触碰）。
- **缺页读数注意**：
  - `handle_data_fault` 按本次缺页处理期间 `swap_requests` 是否增加，将样本归入 `with_swap`（发生交换 I/O）或 `no_swap`（未发生交换 I/O）；计时从内核数据缺页处理函数入口到返回，不含装载或 QEMU 启动。
  - `peak_pages` 报告单个进程可换页数据段的最高实际驻留页数（必须 `<= 32`）。
  - 汇总总缺页数时按 `no_swap` 与 `with_swap` 两类样本数相加；某类样本为 0 表示未触发，不读作 `0 μs`。

### 4.2 换页策略、稳态满槽与三阶段切换对照（[`host/mem_strategies.py`](host/mem_strategies.py)）

直接运行：`python3 tests/host/mem_strategies.py --repeat 5`。所有观测快照先记录在内核 `MEM_OBSERVE_EVENTS` 内存数组中，负载全部退出后才输出串口，避免串口打印污染阶段计时；所有结果直接在终端汇总展示，不向磁盘写入 CSV/HTML。

每轮包含 11 次独立 QEMU 启动，覆盖五类策略验证：

1. **热页保护与冷页扫描（`hot`，1 次启动）**：先写并回读 8 个热页（`hot_before`），再单次顺序扫过 128 个冷页（`cold_scan`），随后立即重访最初 8 个热页并校验内容（`hot_after`），直接量化一次长冷扫造成多少热页失驻。
2. **相邻顺序 vs 跳过邻页的成组开关对照（`adj_batch` / `adj_single` / `skip_batch` / `skip_single`，4 次启动）**：利用同一内核的 `memobserve`（允许 64 KiB 成组）与 `memobserve-single`（仅允许 4 KiB 单页）分别测试“访问 0..16 页后继续访问相邻 17..31 页”与“访问 0..16 页后跳去访问 32..46 页”（测量窗口结束后另有 `drain` 阶段施压淘汰未用页，不混入测量窗口耗时）。并排汇报两策略的交换读请求差、读取字节差及预读邻页使用/浪费页数。
3. **同一进程连续三阶段切换（`transition_single` vs `transition_batch`，`memphase.elf`，2 次启动，偶轮反转先后顺序）**：
   - `prefix`（连续扫描）：顺序读第 `0 .. 20` 页（第 16 页触发一次 64 KiB 成组读入，装入 15 个预读邻页 `17 .. 31`，本阶段立即用到 `17 .. 20` 共 4 页，余下 11 页留在驻留集中记为 `pending_at_end=11`）；
   - `jump`（跳到远区）：跳至第 `64 .. 111` 页顺序读 48 页，使上一阶段留下的 11 个未访问预读页在本阶段被逐出（记为 `wasted=11`），同时在稳态冷干净页回收机制下检验远区顺扫自身的成组换入效果（`48 → 33` 请求）；
   - `reuse`（八页热集重访）：对刚读热的 `111 .. 104` 页倒序重访 16 遍（128 次触碰），验证两策略均为 `0` 缺页、`0` 交换读。
4. **稳态满槽冷干净页回收对照（`steady_single` vs `steady_batch`，`memsteady.elf`，2 次启动）**：先访问 32 页填满进程全部 32 个驻留槽，再依次测量 96 页稳态纯顺扫（`steady_scan`）与 80 页顺扫加 8 页热集交错重访（`steady_mix`），直接核验满槽状态下 `read_page_group` 仅挑选 `!(PTE_A | PTE_D)` 冷干净槽回收的成组次数与零热集伤害。
5. **多进程驻留隔离（`solo` vs `mixed`，2 次启动）**：同一热进程循环访问 8 个预热页 64 遍（每遍后短暂睡眠），对比其单独运行与伴随另一反复扫描 128 页的子进程同跑时的缺页增量与窗口用时，验证每进程独立 32 页驻留预算的防干扰效果。

**字段口径**：终端汇报中的 `prefetched`、`useful`（首次观察到 `PTE_A` 置位）、`wasted`（直至被淘汰也未置 `PTE_A`）以及成组与回退细分计数 `groups`、`already_mapped`、`insufficient_slots`、`block_unavailable` 均为**本阶段增量**；`pending_at_end` 为**阶段结束时刻仍驻留但尚未被访问的快照数**。因预读页可跨阶段存活，切勿用单行的 `useful / prefetched` 直接算命中率。跑完所有轮次后，终端自动输出双策略三阶段中位数 `[最小, 最大]` 并排汇总表；日常交互也可在 `eastos>` 中依次输入 `memobserve-single memphase.elf`、`memobserve memphase.elf`、`memobserve-single memsteady.elf`、`memobserve memsteady.elf` 现场查看。

---

## 五、文件系统性能与本地并发专项（阶段 `[5/6]`，`make test-fs`）

### 5.1 运行方式与适用边界

```sh
make test-fs TEST_REPEAT=5                                    # 基础文件基准 + 单核并发 + ABI 自测
python3 tests/host/fs_bench.py --case <io|meta|mixed> --repeat 1  # 单跑某一基础用例
python3 tests/host/fs_clients.py --repeat 1              # 单跑 1 / 2 / 4 进程单核并发
make test-fsops                                          # 只跑第二步文件系统 ABI 自测
```

**测量边界说明**：当前主线采用按需分配的**多级目录树文件系统**（**容量跟随设备可用空间：16 MiB 盘 7 MiB、256 MiB 盘 245 MiB、3 GiB 盘 3061 MiB；文件数据按 4 KiB 块按需增长**）。
- **读取（热读）**命中上限为 1 MiB 的（256 行 × 4 KiB）写穿块缓存时直接从缓存拷贝字节，测量的是系统调用与内存拷贝开销，不是物理磁盘读带宽；块缓存未命中才会向数据盘发起 1 次 4 KiB 整页读；
- **写入与创建**每次先在写穿缓存中改好 4 KiB 块并整块提交（1 次 `data_transfer_page`），再把 inode 发布到非活动 Bank（1 次带 CRC32 的 512 B `block_write`）；改写已有块会先做一次写时复制（复制旧块到新块），把旧块留给可回退的上一代。报告中的带宽以用户态成功读写的**逻辑字节**为分子——例如一次 64 B 覆写同样触发整套 4 KiB 块 + 元数据同步落盘，其 MB/s 自然远低于 4 KiB 整块写，而逻辑 IOPS 相近，这是同步块提交结构的真实特征。

核对空盘容量时，可直接读串口的 `[fs] formatted` 行：`device` 是整盘 MiB，`data` 同时给出完整块数、每块字节数和取整后的 MiB。精确比较不同镜像时用块数乘以块大小，已写入并通过重启校验的文件字节数另计。[扇区布局图](../docs/images/disk-layout-3g.svg) · [格式化输出](../kernel/fs/ramfs.c)

### 5.2 基础用例（`fs_bench.py`）

1. **顺序整文件与小块随机选文件 I/O（`io`）**：预建 8 个带版本编码的 1 KiB 文件。依次测量：`seq/write`（循环写 1,024 次 1 KiB）、`seq/read`（循环读 1,024 次 1 KiB，每次读前先故意污染接收缓冲区再逐字节核对）、`small/read` 与 `small/write`（固定种子伪随机挑选 8 个文件之一，各执行 1,024 次文件头部 64 B 读或覆写校验），并在末尾验证 64 KiB 单文件顺序写入与逐字节读回。
2. **目录元数据（`meta`）**：在计时外先创建 `/meta-fixture` 预占 1 个目录槽；随后计时测量其余 **15 个文件槽的连续创建**（`meta/create`；计时后继续在同一目录创建 16 个文件并逐个回查，证明容量按盘增长而非写死 16 槽）、**2,048 次已有文件随机命中打开并关闭**（`meta/open`），以及 **2,048 次不存在文件名查找返回 `-K_ENOENT`**（`meta/miss`）。注意：单轮创建仅 15 个样本，只读最小/均值/最大，不据此解读 P99.9。
3. **八窗口持续混合负载（`mixed`）**：在 8 个文件上连续运行 `mix01 .. mix08` 八个窗口，每窗 1,024 次操作（严格 75% 读 / 25% 写，64 B 与 1 KiB 各半），写入递增文件版本号、读取实时校验对应版本。终端同时给出每个窗口的端到端速率和八窗直方图合并总览 `mixall`（每类读 3,072 样本、每类写 1,024 样本，足以支撑 P99.9 区间定位；**切勿将 `mixall` 与 `mix01..mix08` 重复累加**）。

### 5.3 单核本地多进程并发（`fs_clients.py`）

分别冷启动 QEMU 测试 **1、2、4 个并发客户端子进程**。各子进程操作各自独立的小文件，同步等待共同起始时刻后，在同一个 **0.5 秒**来宾时钟窗口内循环执行「7 次 64 B 读 + 1 次 64 B 写」（每次完整经历打开、读写、关闭）。仅统计窗口截止前完整收尾的批次，测量期间严禁串口输出。终端依次汇报各 PID 的读写次数、吞吐与起跑滞后、同窗口总吞吐，以及相对同轮单进程的扩展倍数（在单核上共享同一颗 CPU 时，总吞吐持平或小幅波动属正常调度表现）。

### 5.4 文件系统 ABI 自测（`fs_ops.py` → `make test-fsops`）

按第 2 关要求逐项验证（来宾程序 `guest/fs_dir.c`、`fs_file.c`、`fs_seek.c`、`fs_chunk.c`、`fs_hold.c`、`fs_after.c`、`fs_fill.c`、`fs_verify.c`）：

1. **目录与改名**（`fs_dir.elf`）：多级 `mkdir`、`EEXIST`/`ENOENT`/`ENOTDIR`/`EISDIR`、列目录输出、同目录改名、把整个子目录移到别处、把文件移进另一目录、非空目录 `unlink` 返回 `-ENOTEMPTY`、目录移进自身子树返回 `-EINVAL`、删除根返回 `-EINVAL`；
2. **文件操作**（`fs_file.elf`）：独占创建 `-EEXIST`、`O_TRUNC` 后读到 0 字节、`O_APPEND` 即使先 `seek(0)` 也写到文件尾、两个独立句柄偏移互不影响、`SEEK_SET/CUR/END` 返回值与负偏移/非法 `whence`/超 4 GiB 的 `-EINVAL`；
3. **空洞、旧块与小块顺序追加**（`fs_seek.elf`、`fs_chunk.elf`）：`seek` 到 8192 再写 4 B，读回 8196 B 中前 8192 B 必须全 0；先写满 0xAA 再 `unlink`，新建文件 `seek` 到 4096 写 4 B，空洞区间不得读出旧块内容；打开中的文件 `unlink` 后名字立即消失、旧句柄仍能读完，关闭后 `fd` 失效返回 `-EBADF`；`fs_chunk.elf` 另验证 512 B 步长顺序写大文件不会打散 56 段 extent 上限；
4. **退出自动回收**（`fshold.elf` + `fsafter.elf`）：前者写 5 MiB 后 `unlink` 且**不 close** 就退出；后者再写 4 MiB 并读回校验，若退出路径没有关闭句柄就会 `-ENOSPC`；
5. **满盘删除再写 + 跨重启**（`fsfill.elf` + `fsverify.elf`）：写满 16 MiB 镜像得到 1911 块（7,827,456 B），`unlink` 后重新写 3 MiB 与 marker，重启后逐字节校验。

### 5.5 挂载策略与掉电恢复（`fs_robust.py` / `fs_power.py` → `make test-fs-robust` / `make test-fs-power`）

**挂载策略**（`fs_robust.py`，来宾 `fs_seed.c`、`fs_data.c`）：直接改临时镜像的超级块扇区来构造四种盘面。

| 构造方式 | 期望 |
| --- | --- |
| 全新 16 MiB 空镜像 | 两个超级块扇区全零 → 自动格式化，写入 `/data` 成功 |
| 翻转第 0 份超级块的几何字段 | 仍挂载（用第 1 份），`/data` 逐字节读回正确 |
| 两份超级块的几何字段都翻转 | 打印 `mount refused: superblock damaged …`，调用返回 `-EINVAL`，文件系统区 `sha256` 前后一致 |
| 两份超级块都改成 `version=2` 并重算 CRC | 打印 `unsupported on-disk version 2 … no migration`，拒绝挂载且不改盘 |

**掉电与并发**（`fs_power.py`）：

1. **中途 kill**：来宾先写 2 MiB 的 `/keep` 并 close，再开始写 `/torn`；宿主看到 `[power] keep closed` 后等 1.5 s **直接 `kill` QEMU（不发 halt）**。重启后 `/keep` 逐字节校验通过，并继续新建 512 KiB 的 `/after` 写入读回。
2. **大文件 + 换页并发**：来宾 `spawn memseq.elf` 制造缺页/换页，父进程同时写完并读回 4 MiB 的 `/concurrent`；正常关机重启后由 `fs_page_check.elf` 逐字节校验。一次运行实测 `swap_requests=590`、成组 12 次。

---

## 六、VirtIO 磁盘块设备性能专项（阶段 `[6/6]`，`make test-disk`）

本专项绕过 RAMFS 文件层，在来宾内核 [`kernel/drivers/block/disk_bench.c`](../kernel/drivers/block/disk_bench.c) 中直接测量同步 `virtio-mmio` 块驱动（明确标记队列深度 **`QD=1`**）。

### 6.1 运行命令与四重防误写保护

```sh
make test-disk TEST_REPEAT=5                                 # 常规四组用例 × 5 轮（共 20 次启动）
python3 tests/host/disk_bench.py --case rand4 --repeat 1 # 单跑指定用例（seq|rand4|rand8|mixed）
python3 tests/host/disk_bench.py --case soak --repeat 1  # 可选：同一镜像连续 8 窗 × 5 秒（约 40 秒）持续压测
```

为确保裸盘写压测绝对不会损坏开发者的日常数据镜像：
1. 宿主机为每个用例独占创建 **64 MiB（131,072 扇区）临时镜像**，仅在扇区 `65535` 写入 512 B 签名 `EASTOS-DISKBENCH-SCRATCH-V1`。
2. 内核 `diskbench_open_scratch` 在首笔 I/O 前强制核对：设备可写、容量**恰好等于** `131072` 扇区，且扇区 `65535` 全扇区字节匹配签名；日常 16 MiB 数据盘或无签名镜像一律直接拒绝。
3. 所有裸盘读写被硬件边界检查锁定在后半盘扇区 **`[65536, 131072)`（32–64 MiB）**，低地址处的文件系统区、恢复区与交换区物理不可达。
4. 用例结束立即关闭内核测试开关并在宿主机校核关机后清理临时镜像。

### 6.2 负载组织与统计口径（`disk_bench.py`）

- **`seq`（64 KiB 顺序读写）**：对 32 MiB 测试区的 512 个 64 KiB 块连续顺写再顺读逐字校验，**用不同数据版本重复两遍**（防止误读旧残留通过），每方向各 1,024 次请求、64 MiB。
- **`rand4` / `rand8`（4 KiB / 8 KiB 随机读写）**：用固定种子置换选出 1,024 个不重复对齐块位置，按同一乱序先写后读并逐字校验（每方向各搬运 4 MiB 或 8 MiB）。
- **`mixed`（4 KiB 八窗口 75/25 混合）**与可选 **`soak`（40 秒持续混合）**：预填充 32 MiB 版本基线（不计入耗时）后，连续运行 `mix01 .. mix08` 八个窗口（`mixed` 每窗固定 768 读 + 256 写；`soak` 每窗至少跑满 5 秒来宾时钟）。每次写递增该 4 KiB 块版本号，每次读实时核对确切版本；**八窗结束后还在计时外把所有被写过的块逐一重读复核最新版本**。
- **区分两类速率分母**：终端汇报分别区分“请求计时累计”（以该方向所有请求的驱动调用耗时之和为分母）与“完整阶段”（以包含数据填充、校验与循环开销的整个阶段墙钟为分母）。读紧跟在写之后执行，可能受宿主机操作系统页缓存加速，**不可将其表述为物理冷盘介质读延迟**。

---

## 七、跨分支／多版本同负载横向对照（`make test-compare-all`）

当需要公平对比原始基线 `main`、主分支 `try1`、队友分支 `try2` 或某一优化前后的两个内核提交时，不能使用只存在于某一分支的私有命令，而应使用独立的公共对比构建与轮转驱动 [`host/compare_all.py`](host/compare_all.py)。

### 7.1 隔离构建机制（`build-compare/`）

执行 `make build-compare-all` 时，Makefile 强制指定 `BUILD=build-compare COMPARE_RAW=1`（若 `BUILD` 不是 `build-compare` 则直接编译报错中止），仅在隔离产物目录中开启 `-DEASTOS_COMPARE_RAW`，编入最小裸盘容量查询与 `cmpdisk` 测试命令以及公共来宾程序（`cmpseq.elf`、`cmprand.elf`、`cmphot.elf`、`cmpfs.elf`、`cmpfsext.elf`、`proccommon.elf` 等），**日常 `build/kernel.elf` 不含此类对比桩代码**。

### 7.2 单版本检查与多版本轮转对照命令

```sh
# 1. 在当前分支单独编译并验证通用对比套件可跑通
make test-compare-all TEST_REPEAT=1

# 2. 在隔离工作树中对多个历史提交或分支做 6 轮交替对照（示例：对比两个提交或三分支）
run=$(mktemp -d)
git worktree add --detach "$run/prev" <基线提交号>
git worktree add --detach "$run/opt"  <候选提交号>
make -C "$run/prev" build-compare-all
make -C "$run/opt"  build-compare-all

python3 "$run/opt/tests/host/compare_all.py" --repeat 6 \
  --area process --area filesystem \
  --target prev="$run/prev/build-compare/kernel.elf" \
  --target opt="$run/opt/build-compare/kernel.elf"
```

- `--target <标签>=<kernel.elf路径>` 支持标签 `main`、`try1`、`prev`、`opt`、`try2`；`--area` 可选 `memory`、`process`、`filesystem`、`disk`（省略则四项全跑）。
- 启动前驱动自动计算并核对所有目标目录内同名来宾 ELF 的 **SHA-256 哈希完全一致**；每轮自动轮转各版本的出场顺序，偶数轮反转用例顺序，测试结束直接在终端按子系统输出各版中位数对比表（不写入 CSV 文件）。
- **横向归因边界**：
  - `memory` 公共负载（2 页热驻、12 页顺序与乱序）在 `main`（3 槽）、`try1`（32 槽）、`try2`（默认 3 槽）上的驻留预算不同，跨分支差异包含驻留预算差异，评估同预算下 64 KiB 成组换入请使用第四节的 `mem_strategies.py`；
  - `filesystem` 公共负载取三版最大公约数（4 文件 1 KiB 读写、8 文件创建与查找、64 B / 1 KiB 75% 读混合），不测试 `try2` 独有的 64 KiB 文件或子目录；
  - `disk` 公共负载统一使用三版驱动均支持的 `512 B, QD=1` 请求尺寸（同样带 64 MiB 扇区 `65535` 签名保护），不代表 `4 KiB` / `64 KiB` 批量传输的吞吐上限。

---

## 八、统一统计口径、排错清单与扩充规范

### 8.1 时钟换算与对数桶最近秩百分位（P99 / P99.9）

- **时间单位**：所有内核与用户态探针均读取 RISC-V `rdtime`（10 MHz），`1 tick = 0.1 μs`，`10,000 ticks = 1 ms`。跨轮汇总优先使用原始 `ticks` 与样本数 `n`，或对各轮指标取**中位数 `[最小值, 最大值]`**。
- **P99 / P99.9 闭区间报告**：进程、文件系统与裸盘专项在内核或来宾侧采用按 2 倍扩张的对数直方图桶（`[0]`、`[1]`、`[2,3]`、`[4,7]` … ticks）统计延迟，避免在受限内存中保存成千上万个逐请求时间戳。宿主机按最近秩（如 `n - floor(n/100)` 或 `ceil(0.99 * n)`）定位所在桶，并用实测 `min_ticks` / `max_ticks` 收窄上下界，输出形如 `[102.4, 204.7] μs` 的**真实闭区间**，绝不取桶中点伪装精确值。当样本数 `< 100`（对 P99）或 `< 1,000`（对 P99.9）时，最近秩退化为最大值，终端显式标注“样本不足”；**严禁将各轮的 P99 区间再做算术平均**。

### 8.2 高频异常现象与排查顺序

| 现象 | 排查路径与处理原则 |
| --- | --- |
| 卡在等待 `eastos>` 或 QEMU 提前非零退出 | 查看失败诊断打印的最后 30 行串口日志，核对交叉编译器目标架构（须为 `riscv64`）、`build/boot.tar` 是否完整生成；此时无有效性能样本 |
| `alloc`、`pressure` 或 `memreclaim` 报结束空闲页不等于基线 | 属于物理页或交换槽所有权泄漏。先查 `release_task`、测试压力页释放路径及失败回滚分支，严禁用延迟数据掩盖账目不闭合 |
| 任何用例退出码不为 `37` 或出现 `FAIL stage=...` | 先修正确性再测性能：核对页置换回读内容、文件版本号校验或预期错误码（`-ENOENT` / `-ENOSPC` / `-ENOMEM`），失败轮不得混入性能表 |
| `disk_bench` 报 `stage=scratch` | 目标镜像未通过 64 MiB 容量或扇区 `65535` 签名校验。必须通过 `host/disk_bench.py` 或 `compare_all.py` 自动创建临时镜像，严禁在日常数据盘上伪造签名 |
| 事件计数（缺页、请求数）完全不变，但单轮最大耗时突刺 | QEMU 受宿主机后台调度与 I/O 缓存抖动影响。保留该轮日志并在空闲宿主机复跑 5–6 轮，同时观察中位数与直方图 P99 区间，不凭单次最大值下定论 |

### 8.3 扩充新测试用例规范

1. **先定断言与错误码**：新功能或边界回归需先明确输入条件、预期返回值（或精确内核错误码）及资源账目闭环（空闲页、任务槽、磁盘字节），功能正确性与性能基准分开立项。
2. **来宾与宿主机分离**：在 `tests/guest/` 编写零外部依赖（`-ffreestanding -nostdlib`）的来宾程序，在 [`tests/tests.mk`](tests.mk) 注册构建并加入 `USER_APPS`（打入 `boot.tar`）；在 `tests/host/` 复用 `qemu_session.py` 驱动串口交互与校验，测量窗口内避免串口打印。
3. **接入总入口**：确认单脚本在全新临时盘上可稳定重复通过后，再接入 [`tests/tests.mk`](tests.mk)（由根 [`Makefile`](../Makefile) 自动引入）的 `test` 或对应 `test-*` 目标，并在本手册更新用例口径与终端输出说明。
