# EastOS 项目指南

EastOS 是一个可以在 QEMU 上启动的 64 位 RISC-V 内核。开发时，VS Code 通过 SSH 打开 Ubuntu 上的源码，Ubuntu 负责编译，QEMU 模拟运行内核的 RISC-V 计算机。看到 `eastos>` 时，你已经进入自己编译的内核。

[分页优化实验与数据](README-optimization.md)

## 撤回一次文件修改，保留之后的编辑

假设配置文件里的一次修改动了两个字段。之后另一个任务修正了第三个字段。整文件恢复会一并丢掉第三个字段；EastOS 的 `unwrite` 可以只撤回前两个字段。用户在目标修改前后各做一次 `checkpoint`，此后重启仍可撤回。当前接口位于内核监视器，适用于根目录下最长 1 KiB 的普通文件。

| 命令 | 实际效果 |
| --- | --- |
| `checkpoint /draft` | 保存当前内容。整张数据盘共两个保存位置，所有文件共享，第三次保存覆盖最早一次。 |
| `unwrite /draft` | 比较同一文件的两个连续保存点和当前内容。只撤销这两个保存点间的差异，保留后来发生在其他字节的编辑。 |
| `restore /draft` | 用该文件最新的有效恢复点整文件替换同名文件。 |
| `recoveras /draft /copy` | 将源文件最新的有效恢复点写入新文件，保留工作版本。目标已存在时返回 `-17`。 |

**冲突处理。** 某字节在两个保存点间没有变化时保留现值。若发生变化，现值等于后一个保存点时恢复为前值，已经等于前值时跳过，出现第三个值则返回 `-11`。先在内存中完成整文件检查，再使用活动文件的双副本提交。因此最后一个差异处遇到冲突，也不会把前面的字节改掉。该语义以字节值判断，无法识别期间修改后又写回相同值的历史。三份内容长度不同时拒绝选择性撤回，仍可使用整文件恢复或另存。

**普通文件的双副本。** 新写的副本在元数据扇区原有保留区存放格式标记和 CRC32，校验元数据字段和有效文件内容。挂载时在两个副本中选择代数最高的有效版本。某一副本的记录头或内容损坏时可从另一份读回。两份都损坏时保留原槽，健康文件仍可查找；不能确定归属的名字返回错误，避免覆盖损坏槽。旧格式保留区为零，可继续读取，下一次成功写入产生带校验的新副本。旧格式没有内容校验。本轮覆盖正常重启和关机后的定点损坏，物理掉电未测。复现双文件恢复、淘汰次序和损坏回退可运行 `make test-recovery`。[恢复回归与跨版本读盘日志](user/tests/results/recovery-wake)

**磁盘预算。** 本分支从 `d980788` 开发。普通文件沿用扇区 0–95，恢复点使用 96–101（3 KiB），交换区从 128 开始。每个恢复点以两个扇区存内容，再用一个扇区提交文件名、长度、代数和 CRC32。写保存点按全盘代数轮换。恢复时检查两个槽，从同名文件的有效保存点中选择代数最大的一份；两个已占用的槽都损坏时返回错误。普通文件写入不触发保存点写盘。

**现场复现。** 在 Ubuntu 中运行 `make run DATA_DISK="$(mktemp)"`。在 `eastos>` 下逐行执行：

~~~text
run revision.elf
checkpoint /draft
run revision.elf
checkpoint /draft
run revision.elf
unwrite /draft
recoveras /draft /copy
halt
~~~

前三次运行用户程序依次建立 1024 字节文件、修改偏移 17 和 770、再修改偏移 513。撤回后，前两处恢复，偏移 513 保留后来写入的 1。想观察冲突，可在全新临时盘重复操作，在 `unwrite` 前额外运行一次 `revision.elf`，它会把偏移 770 改成第三个值，撤回将返回 `-11`。

**自动验收。** `make test-recovery` 在独立临时盘上实跑用户程序、多次关机再启动 QEMU，并从盘上解码普通文件记录，核对全部 1024 字节。覆盖重复撤回、晚位置冲突整次拒绝、恢复另存、目标已存在、整文件恢复、损坏一份回退、两份均损坏时拒绝恢复。损坏用例在虚拟机关机后翻改恢复区数据；物理断电、硬件写缓存及多核并发故障未验证。完整回归命令为 `make test TEST_REPEAT=2`。[专项日志](user/tests/results/recovery-point/special.log) · [完整回归](user/tests/results/recovery-point/regression.log)

**调研与实现来源。** BirdOS 团队在项目仓库记载其获 2024 年华东区域赛 OS 原理赛道一等奖，其文件恢复设计利用索引信息。杭州电子科技大学确认 NoAxiom 获 2025 年全国内核实现赛道一等奖，作品实现了 VFS、异步文件 I/O 和页缓存。本分支从 EastOS 原有双副本结构出发独立编写，新增的是固定 3 KiB 预算下的跨重启选择性撤回、冲突检查及恢复另存。版本比较和 CRC32 都是已知技术，全球首创性未经验证。[BirdOS 项目](https://github.com/laojiahuo2003/bird-OS) · [杭电获奖报道](https://is.hdu.edu.cn/2025/0826/c8884a284988/page.htm) · [NoAxiom 技术说明](https://github.com/NoAxiom/NoAxiom-OS)

本轮由 OpenAI Codex（GPT-6）根据用户提出的独立开发要求，辅助完成作品调研、方案设计、内核及用户态实现、QEMU 测试和说明撰写。

## 同一周期任务在三种后台负载下的唤醒延迟

QEMU virt 单核、128 MiB、每次使用新数据盘。前台使用同一份 `wakeprobe.elf`，采样 20 次 `sleep(1 ms)`，四个后台进程共享两秒来宾时钟窗口。六轮覆盖三种负载的全部排列顺序。P95 取每轮第 19 小的额外延迟（往返时间减 1 ms）。表中为六轮中位数 [最小, 最大]。

| 后台工作 | 前台 P95（ms） | 前台每轮最大值（ms） | 四个后台进程两秒完成量，中位数 |
| --- | ---: | ---: | ---: |
| CPU 循环 | 9.283 [9.246, 9.409] | 9.374 [9.277, 9.533] | 5,472,394.5 个循环块，每块 1024 次迭代 |
| 循环扫描 64 个页，每页读一个字节 | 9.115 [9.070, 9.134] | 9.157 [9.086, 9.379] | 32,051 次页访问 |
| 反复向各自的小文件覆盖写 64 字节 | 9.389 [9.201, 9.483] | 9.531 [9.306, 10.650] | 4,605 次成功的打开、写入和关闭 |

扫描组的交换请求中位数为 31,991；CPU 和写文件组均为零。写入组 CSV 的 `payload_write_requests` 从成功写入次数推算，每次普通文件提交还需要一次元数据写。三组工作单位不同。写盘组出现本次最大的单样本延迟，P95 范围与 CPU 组重叠。本实验没有逐次测量设备等待时长，尚不足以将延迟归因于同步驱动，保留当前调度与驱动。运行 `make test-wake-mixed TEST_REPEAT=6` 可复测。[全部 360 个样本及工作量](user/tests/results/recovery-wake/rounds.csv)

文件完整性保护有可测的代价。同负载交替六轮，对照改动前的 `0334c80`，512 次整文件写的累计耗时中位数从 228.62 ms 升至 247.74 ms（+8.4%），混合吞吐从 7,626 降至 7,001 ops/s（−8.2%）。这是整项变更的端到端差异。新写入的普通文件获得内容损坏检测和副本回退。完整回归命令为 `make test TEST_REPEAT=2`。[逐轮文件测试](user/tests/results/recovery-wake/fs.csv) · [完整回归日志](user/tests/results/recovery-wake/regression.log)

## 进程调度：让到期任务及时运行

在一个 hart 上，四个计算进程轮流使用 CPU，第五个进程每次睡眠 1 ms。旧调度器走到该进程的槽位才检查唤醒时间。现在，每次准备分配一个普通就绪槽位时，调度器会检查正时长睡眠的任务；如果已有任务到期，优先选择截止时间最早的一个。被让出的普通槽位保留在游标处，下一次正常派发后才能再次提前唤醒。主动让出、零时长睡眠、等子进程以及串口输入都不进入到期优先集合。空闲时仍沿用原有定时器与 WFI。

这是对轮转调度的局部改动。运行中的用户任务仍须到下一个调度点才会让出 CPU；串口回显延迟、多核扩展和硬实时上界均未测量。

### 测量方法

基础提交为 `649b8c5`，包含文件恢复和此前的内存机制。对照提交 `feca7c8` 仅加入测试负载，沿用原调度器；候选为 `c10dc23`。使用相同的启动归档、QEMU virt 单核和 128 MiB RAM，每次启动使用全新数据盘，六轮按照 AB、BA 交替。

`wakeprobe.elf` 启动四个 CPU 工作进程，在同一段两秒的来宾时钟窗口内累计每个进程完成的循环块（每块 1024 次迭代）。前台任务连续调用二十次 `sleep(1 ms)`，从进入系统调用前到返回后读取来宾时钟，再扣除请求的 1 ms。这个额外时间包含系统调用本身和调度等待。二十个计时样本均在后台服务窗口结束前完成，记录与串口输出延后至子进程回收之后。

| 指标 | 原轮转 | 到期优先 | 变化 |
| --- | ---: | ---: | ---: |
| 每轮中位额外延迟（ms） | 39.54 [39.51, 39.6] | 9.13 [9.11, 9.17] | -76.91% |
| 每轮最大额外延迟（ms） | 40.04 [39.78, 40.68] | 9.4 [9.2, 9.79] | -76.53% |
| 后台总工作量（循环块） | 5,568,682 [5,426,889, 5,704,739] | 5,526,379.5 [4,995,501, 5,724,095] | -0.76% |
| 最慢后台进程（循环块） | 1,382,238 [1,342,303, 1,414,651] | 1,367,335 [1,236,543, 1,406,977] | -1.08% |

表中为六轮中位数 [最小, 最大]。“每轮最大额外延迟”是二十次采样的最大值，再对六轮做汇总。后台总工作量和最慢工作进程计数均越大越好。常规进程测试另用共同 ELF 和新盘交替六轮，覆盖创建、回收、任务槽恢复、主动让出与计算负载。所有指标的极值与逐轮占优次数均在汇总 CSV 中。

六轮的前台唤醒中位数和最大值均下降。后台工作总量五轮下降，最慢工作进程六轮都下降，中位数分别少 0.76% 和 1.08%。常规进程对照中，主动让出与 CPU 负载的耗时中位数分别增加 0.22% 和 0.82%，区间重叠。建议对需要定时响应的单核混合负载采用此改动；现有数据不足以推断纯计算任务有吞吐收益。

[唤醒的 240 个计时样本与逐进程计数](user/tests/results/deadline-wakeup/wakeup.csv) · [常规进程逐轮数据](user/tests/results/deadline-wakeup/process.csv) · [全部汇总](user/tests/results/deadline-wakeup/summary.csv) · [两轮完整回归日志](user/tests/results/deadline-wakeup/regression.log)

### 复现调度实验

在已取得本分支提交的仓库根目录执行。启动两次构建的内核时，共用同一个字节一致的测试归档。

~~~sh
run=$(mktemp -d)
git worktree add --detach "$run/rr" feca7c8
git worktree add --detach "$run/candidate" c10dc23
make -C "$run/rr"
make -C "$run/candidate" test TEST_REPEAT=2
mkdir -p "$run/pair/rr" "$run/pair/candidate"
for v in rr candidate; do
  cp "$run/$v/build/kernel.elf" "$run/pair/$v/"
  cp "$run/candidate/build/boot.tar" "$run/pair/$v/"
done
cd "$run/candidate"
python3 user/tests/host/wakeup.py --rr ../pair/rr/kernel.elf \
  --candidate ../pair/candidate/kernel.elf --rounds 6 --csv ../wakeup.csv
for v in ../rr .; do make -C "$v" build-compare-all || exit 1; done
python3 user/tests/host/compare_all.py --area process --repeat 6 \
  --target prev=../rr/build-compare/kernel.elf --target opt=build-compare/kernel.elf --csv ../process.csv
~~~

本次由 OpenAI Codex（GPT-6）辅助完成调度策略、用户态负载、QEMU 对照实验及结果说明。

### 混合页置换与自适应时间片的独立对照

本轮保留按 4 KiB 回收的 Clock 和已有的到期优先轮转。两个候选都在隔离工作树中编译运行。共同起点为 `4267725`，包含前述定时唤醒改进。通用负载同时运行原始 `try1` 的完整测试合并提交 `882b549`。候选与共同起点之间各只差一项策略，才能将差异归因到该策略。

**换页。** 每个进程有 32 个驻留槽。一次成功的 64 KiB 顺序预读会填入 16 条普通页表项，此后每个 4 KiB 页独立获得访问位、脏位，也能独立被换出。候选在 `kernel/mm/vm.c` 的 `data_page` 中优先寻找冷的干净页，每次缺页最多额外跳过 32 次冷脏页。实验保持预读门槛、驻留预算和交换区不变。

| 同一来宾阶段 | 现有 Clock | 优先回收干净页 |
| --- | ---: | ---: |
| 扫描 128 页后重访 8 个先前写过的页，缺页次数 | 8 [8, 8] | 0 [0, 0] |
| 同阶段耗时，µs | 555 [479, 866] | 27 [24, 32] |
| 写满 32 页后，循环读 8 个新页 16 遍，缺页次数 | 8 [8, 8] | 128 [128, 128] |
| 同阶段耗时，ms | 2.79 [2.39, 3.87] | 8.37 [8.08, 9.09] |
| 随后校验原来 32 页内容，缺页次数 | 16 [16, 16] | 2 [2, 2] |

表中为六轮中位数 [最小值, 最大值]。新负载逐页校验了数据。它让写过的页冷下来，转而反复读取另一小组页。在这里，偏爱脏页让本可在 32 个槽中容纳的 8 页热集反复从交换区读回。相邻批量和跳过邻页的测量窗口中，两种策略的缺页次数分别同为 17 和 32。保留原 Clock。CLOCK-Pro 对被逐出页的有限历史进行跟踪，可以解释访问历史与回收成本的区别，本轮没有实现或测试 CLOCK-Pro。[CLOCK-Pro 原论文](https://www.usenix.org/legacy/publications/library/proceedings/usenix05/tech/general/full_papers/jiang/jiang_html/index.html)

**进程调度。** 在 `kernel/proc/process.c` 的 `run_tasks_profiled` 中独立试验了自适应时间片。上一次用完时间片、且派发时没有定时睡眠任务的进程，可多运行一个时钟节拍。保持原有轮转顺序和到期任务优先规则。这个候选允许一次派发跨过一个 10 ms 定时器边界；定时器仍按原频率中断。它没有建立多级优先队列。

| 同一负载 | 现有到期优先轮转 | 自适应时间片 |
| --- | ---: | ---: |
| 每轮 20 次睡眠的中位额外延迟，ms | 9.160 [9.152, 9.173] | 9.170 [9.151, 9.207] |
| 每轮 P95 额外延迟，ms | 9.306 [9.274, 9.343] | 9.289 [9.254, 9.395] |
| 每轮最大额外延迟，ms | 9.443 [9.340, 9.676] | 9.329 [9.287, 9.414] |
| 四个后台进程两秒总工作量，循环块 | 5,411,070 [5,351,972, 5,436,042] | 5,356,543 [5,276,954, 5,426,112] |
| 通用纯计算用例耗时，ms | 124.36 [121.48, 128.71] | 124.83 [120.35, 129.90] |

额外延迟按睡眠调用往返时间扣除请求的 1 ms 计算，包含系统调用和调度等待。P95 取每轮 20 个样本按升序排列的第 19 个值。候选每轮的最大值都下降，但中位延迟五轮上升，后台总工作量五轮下降。原始 `try1` 在通用纯计算负载的中位数为 143.36 ms，两种后续版本还包含装载器等其他改动。延长时间片的吞吐收益未证实。保留到期优先轮转。完整 MLFQ 和 EEVDF 均未实测。Linux 普通公平调度类从 6.6 起开始由 CFS 向 EEVDF 过渡。[Linux EEVDF 文档](https://kernel.org/doc/html/latest/scheduler/sched-eevdf.html) · [OSTEP 多级反馈队列](https://pages.cs.wisc.edu/~remzi/OSTEP/cpu-sched-mlfq.pdf)

QEMU 5.1.0，RISC-V virt、单核、128 MiB。原始 try1、共同起点和两个候选的 `make test TEST_REPEAT=2` 均通过。专项每组交替六轮，每次启动独立数据镜像。双版本实验使用同一启动归档，三版本通用实验核对同名来宾 ELF 哈希。CSV 中 `prev`、`base` 和唤醒表中的 `rr` 均指 `4267725`；`probe` 是换页候选，`opt` 随专项指对应候选。从本实验分支根目录执行 `bash user/tests/results/clock-slice/reproduce.sh` 可在新工作树复现。原始数据、两份内核补丁、新负载、完整回归日志和哈希均在同一目录。[逐轮 CSV、汇总与复现脚本](user/tests/results/clock-slice)

## 启动数据保护与空读换页演示

开机时两个用户任务验证抢占、轮转、栈、进程号、主动让出和退出。普通文件读写在独立数据盘上的测试验证。启动不会创建或改写 `/worker`。重启用例先把一份 1 KiB 用户文件另存为 `/worker`，再逐字节验证；另一次破坏其两个副本的头部，验证仍能进入监视器并访问健康文件。

在 Ubuntu 上执行 `make run DATA_DISK="$(mktemp)"`，在监视器依次输入 `run eofprobe.elf`、`memobserve readback.elf`、`halt`。第一个程序用 96 个不同的 4 KiB 用户页作为空文件的读缓冲区。相同来宾归档下，旧版 `eec6811` 有 96 次换入、64 次脏页写回、160 次交换请求；当前三项均为 0，均返回 37。第二个程序把文件中的一个字节读入页末，验证短读长度，强制驱逐该页并重新读回内容。改动限定在文件读取与页表脏位的处理，Clock、驻留预算和预读规则沿用原实现。[两版串口记录](user/tests/results/boot-eof/eof.log)

### 文件校验的独立对照

在已经完成上述修复的内核上，仅替换 CRC32 计算。每批六轮交替运行，第二批对调标签以反转首轮顺序。每次独立磁盘启动，来宾 ELF 哈希一致。两版在相同文件编辑与保存点操作后，前 102 个扇区逐字节一致；交叉启动后均恢复并核对了文件内容。两版均通过 `make test TEST_REPEAT=2`。表中为中位数 [最小值, 最大值]。

| 指标 | 批次 | 原 CRC | 查表候选 | 候选占优 |
| --- | --- | ---: | ---: | ---: |
| 512 次整文件写（ms） | crc.csv | 232.92 [215.35, 239.52] | 226.15 [213.81, 311.34] | 4/6 |
| 512 次整文件写（ms） | reverse.csv | 230.70 [220.20, 234.81] | 225.48 [216.90, 243.36] | 5/6 |
| 混合吞吐（ops/s） | crc.csv | 7058.46 [6303.83, 7658.98] | 7283.54 [6732.10, 7595.97] | 4/6 |
| 混合吞吐（ops/s） | reverse.csv | 7466.50 [6883.74, 7649.85] | 7428.68 [6503.73, 7939.23] | 2/6 |

两批结果未同时达到采用条件，保留原 CRC32 实现，查表候选仅留作实验补丁。 采用条件为整文件写与混合吞吐在两批中位数上均改善，且各至少 8/12 轮占优。[逐轮 CSV、兼容性及完整日志](user/tests/results/boot-eof)

## 第一次运行

在远程 VS Code 打开含有 Makefile 的项目根目录，新建终端。需要 GNU Make、RISC-V 交叉 GCC 和配套 binutils、qemu-system-riscv64、Python 3。Makefile 会寻找 riscv64-unknown-elf- 或 riscv64-linux-gnu- 等工具前缀。按顺序执行：

~~~sh
make check-tools
make
make test
make run
~~~

前三步分别检查工具、编译并运行全套测试。`make test` 依次汇报启动／功能回归与换页性能、内存正确性与边界回归、调度性能、内存管理性能、文件系统性能、磁盘块设备性能；全部通过才会显示 `[全套通过]`。只测内存管理性能（不跑三项内存正确性回归）可用 `make test-mem TEST_REPEAT=5`，详见 [内存测试说明](user/tests/README-memory.md)。只测进程与调度可用 `make test-sched TEST_REPEAT=5`，详见 [进程性能手册](user/tests/README-process.md)。只测文件系统可用 `make test-fs TEST_REPEAT=5`，详见 [文件系统性能实验手册](user/tests/README-filesystem.md)。只测块设备可用 `make test-disk TEST_REPEAT=5`，详见 [磁盘性能实验手册](user/tests/README-disk.md)。第四步留下交互式串口。在内核提示符输入以下命令，每行回车一次：

~~~text
run diskhello.elf
run memory.elf
run shell.elf
ls
exit
halt
~~~

第一条验证磁盘程序装载，第二条运行多进程换页测试（预期返回 37）。第三条进入用户态 shell，`ls` 在用户态列文件，`exit` 返回内核监视器，`halt` 关闭模拟机并回到 Ubuntu。要看构建选项用 `make help`；调试时在两个 Ubuntu 终端先后运行 `make debug` 和 `make gdb`（默认 gdb-multiarch）。

## 现场演示：让 EastOS 解释一次程序启动

在实验分支的 Ubuntu 终端运行 `make run DATA_DISK="$(mktemp)"`，使用新的演示数据盘。在 `eastos>` 提示符逐行输入：

~~~text
run sctiny.elf
explain diskhello.elf
explain diskhello.elf
explain missing.elf
~~~

第一行让最近使用的目录项指向另一个程序。接下来的两次 `explain` 都真实执行 `diskhello.elf` 一次，都打印问候并返回 7。以下数字取自 QEMU 专项测试；修改启动归档顺序后，扫描的头数会随之变化。

| 观察项 | 第一次启动 | 紧接着再启动 | 找不到文件 |
| --- | ---: | ---: | ---: |
| 结果码 | 7 | 7 | -2 |
| 目录缓存命中次数 | 0 | 1 | 0 |
| 实际读取的归档头数 | 1 | 0 | 28 |
| 实际读取的 ELF 扇区数 | 4 | 4 | 0 |
| 成功装载的映像数 | 1 | 1 | 0 |

`headers_read` 统计成功读回的 USTAR 头扇区，包括查找缺失文件时读到的结束标记。`sectors_read` 是 ELF 读取实际完成的 512 B 扇区请求数，同一扇区读两次就计两次。第二次启动省去了目录扫描，仍然读取并校验程序内容。一次命令中的子进程装载也计入总数。命令返回后关闭观察；`result` 与普通 `run` 使用同一返回值。

这是一次有真实副作用的执行。专项测试在全新临时盘上连续解释两次 `counter.elf`，计数依次为 1、2。单独验证可用 `make test-explain`，现场演示结束输入 `halt`。[串口实测记录](user/tests/results/explain/demo.log) · [完整回归日志](user/tests/results/explain/regression.log)

## 先理解三个边界

- **内核与用户程序**。内核运行在 S 态，管理硬件和页表；用户进程运行在 U 态，通过 `ecall` 请求内核读写、等待或退出。用户态汇编、C 源码放在 user，替用户进程建立页表和保存调度状态的代码放在 kernel。
- **物理页与虚拟地址**。Sv39 用三级页表把进程看到的地址翻译成物理地址。当前页粒度为 4 KiB，分配器也能提供连续的 64 KiB 块。Clock 换页在进程数据页的驻留配额内运行，代码和栈保持驻留。独立页表使两个进程可以在相同虚拟地址保存不同数据。
- **程序盘与数据盘**。构建过程把用户 ELF（含入口地址和各段布局的可执行文件）打包进启动归档。内核按名查找程序并装入内存。可写数据盘保存文件数据并提供换页空间；counter 示例用两次启动验证持久化。

## 内核怎么读、怎么检查

先追一遍 `run diskhello.elf`。用 VS Code 的 Ctrl+P 搜文件名，打开后用 Ctrl+Shift+O 跳到函数。以下路径都相对于 kernel/。

| 顺序 | 打开的代码 | 检查什么 |
|---|---|---|
| 1 | [main.c](kernel/main.c) 的 kernel_main | 看控制台、异常入口、物理页和 Sv39 页表的初始化顺序，以及何时进入监视器。想追第一条指令，再看 [boot/entry.S](kernel/boot/entry.S) 和 [boot/start.c](kernel/boot/start.c)。 |
| 2 | [commands.c](kernel/console/commands.c) 的 execute | 输入 run diskhello.elf 时如何取出文件名、调用 user_run_disk 并打印返回值。 |
| 3 | [diskelf.c](kernel/loader/diskelf.c) 的 disk_load_elf | 从 USTAR 查找文件、检查 ELF 头和装载段。扇区读取跟到 [virtio.c](kernel/drivers/block/virtio.c)。 |
| 4 | [vm.c](kernel/mm/vm.c) 的 user_run_disk → map_user_image → run_loaded_image | 代码页如何变为用户态可读可执行，独立栈页如何变为可读写，入口地址和初始栈指针在哪里设置。 |
| 5 | [process.c](kernel/proc/process.c) 的 run_tasks | 在这里区分时钟中断和系统调用，跟踪就绪、运行、退出和栈页回收。用户寄存器的保存恢复在 [user_entry.S](kernel/arch/riscv/user_entry.S)。 |

### 按问题查代码

- **内存**：先读 [page.c](kernel/mm/page.c) 的分配与释放，再看 [selftest.c](kernel/debug/selftest.c) 的分配、复用和回收测试。64 KiB 分配块由连续的 4 KiB 页组成。Sv39 映射和访问权限在 [vm.c](kernel/mm/vm.c)。
- **调度**：单核，10 ms 时钟，时间片轮转。定时器入口在 [mtimer.S](kernel/arch/riscv/mtimer.S)。在 run_tasks 中看被抢占的任务如何回到就绪态。
- **文件**：启动盘提供只读 ELF；用户态文件经 [ramfs.c](kernel/fs/ramfs.c) 写入独立数据盘。文件描述符和缓冲区检查在 process.c 的 task_io。

### 自己验一次

1. 在项目根目录执行 `make test`。[测试脚本](user/tests/host/smoke.py) 是验收清单，每个 send 后的 expect 都是一个可观察结果。
2. 执行 `make run`，在 eastos> 先输入 `mem`，记下空闲页数。
3. 输入 `run missing.elf`，预期 result=-2；再输入 `run diskhello.elf`，预期打印 hello from ELF 和 result=7。
4. 再输入 `mem`，对照空闲页数。用 `test` 重跑内核自测，用 `halt` 退出。

需要逐步调试时，在一个 Ubuntu 终端执行 `make debug`，另一个执行 `make gdb`。可在 kernel_main、user_run_disk 和 run_tasks 处设断点。

### 进程与换页验收

在监视器运行 `run memory.elf` 可观察父子进程在相同虚拟地址读写各自的数据，正常退出值为 37。代码和栈常驻。可写段、驻留预算与预读粒度见[当前分页参数](#顺序缺页与-64-kib-成组换入)。

run shell.elf 进入用户态命令行。输入 ls、cat /文件名 或 ELF 文件名，exit 返回监视器。全套测试中的回归阶段会用同一张临时数据盘启动两次 QEMU，验证 /counter 的内容跨启动保留。make run 默认数据盘在 build/east-data.img，make clean 会清理 build；可用 make run DATA_DISK=/绝对路径/east-data.img 单独保管数据。

## 用户程序怎么读、怎么检查

从 [diskhello.S](user/tests/guest/diskhello.S) 的 _start 开始。这是一个独立链接的 RISC-V 程序，可以对照汇编逐行检查。

| 读到哪里 | 在做什么 | 可观察结果 |
|---|---|---|
| 第一次 ecall 之前 | a0 放文件描述符 1，a1 指向字符串，a2 放 15 字节长度，a7 放系统调用号 1。 | 内核将 hello from ELF 和换行符写到控制台。 |
| 第一次 ecall 返回 | a0 收到写入字节数 15，程序减去 8。 | 此时 a0 为 7。 |
| 第二次 ecall | a7 放系统调用号 2，a0 作为退出码。 | 控制权回到监视器，打印 result=7。 |

[user.ld](user/user.ld) 把入口链接到 0x40000000。根目录的 [Makefile](Makefile) 生成 build/diskhello.elf，再将它装入 build/boot.tar。当前加载器支持静态 RV64 ELF64、最多 4 KiB 的只读可执行段和独立分页的可写数据段，栈由内核单独提供。

### 两个示例怎么区分

- [diskhello.S](user/tests/guest/diskhello.S) 是从磁盘装入的程序。在项目根目录执行 `make run`，看到 eastos> 后输入 `run diskhello.elf`。
- [hello.S](user/hello.S) 是编入内核的用户态样例。输入 `run hello` 会看到 hello EastOS 和 exit=0。同一文件里的 user_worker 用于测试轮转、任务栈和进程号。

要检查系统调用，先找用户代码里的 ecall，再读 [process.c](kernel/proc/process.c) 的 run_tasks 与 task_io。系统调用编号在 [stubs.h](kernel/include/compat/stubs.h) 的 syscall_number 中。自动测试在项目根目录用 `make test`，退出模拟器用 `halt`。

### 新的用户程序

[shell.S](user/shell.S) 阻塞读取串口、spawn 子进程并 wait；[memory.c](user/tests/guest/memory.c) 测试多段 ELF、进程隔离和 Clock 换页；[counter.S](user/tests/guest/counter.S) 验证重新启动后仍能读回数据。

## 4 KiB 换页优化：一次请求传一页

一次读写缺页发生后，内核先检查地址是否属于当前进程的数据段。需要腾出页框时，Clock 算法检查驻留页的访问位 A；近期访问过的页清位后再获得一次机会。选中的页如果有脏位 D，说明内存里的内容已经改变，内核先写回，再复用页框读入需要的数据。可以从 `handle_data_fault` 顺着读到 `data_page`。[缺页与置换代码](kernel/mm/vm.c)

### 为什么从 600 次降到 75 次

一页有 4096 字节，在交换区占连续的 8 个 512 字节扇区。原实现循环提交 8 次请求，每次都通知设备并等待完成。现在 `swap_transfer_page` 把起始扇区和整页长度交给 VirtIO 驱动，数据描述符一次覆盖 4096 字节，只需提交并等待一次。普通文件的单扇区读写仍使用 512 字节长度。[块设备驱动](kernel/drivers/block/virtio.c)

| 同一 memory.elf 负载的 QEMU 实测 | 逐扇区提交 | 整页提交 |
|---|---:|---:|
| CPU 读写缺页 | 51 | 51 |
| 成功读入的页 | 51 | 51 |
| 成功写回的脏页 | 24 | 24 |
| 换页请求 | 600 | 75 |

两次都传输了 75 页，即 300 KiB。原先需要 (51 + 24) × 8 = 600 次请求，现在需要 51 + 24 = 75 次，提交次数减少 87.5%。运行时间的变化需要单独计时。此表记录加入 64 KiB 预读前的单页实验。

### 页表切换还做了什么

调度器在进入用户程序时选择它的页表，陷入后切回内核页表。常规切换路径原先在写 `satp` 前后各做一次全局 `sfence.vma`，现在先写入新页表根，再做一次刷新。当前地址空间共用 ASID 0，刷新后处理器才能安全地按新页表解释同一虚拟地址。日志中的 `table_switches` 统计调用切换函数的次数，调度时机会影响该数值。[调度循环](kernel/proc/process.c) · [页表切换](kernel/mm/vm.c)

### 在自己的分支复测

在 Ubuntu 项目根目录执行 `make run`，看到 `eastos>` 后输入 `run memory.elf`。找到这次运行的 `[paging]` 行和随后返回的 `[run] result=37`。每次运行磁盘程序都会重置统计，子进程计入同一轮。

- `faults` 记录 CPU 报告的读写缺页；内核为复制用户缓冲区而主动调页，不增加这个数。
- `page_ins` 和 `dirty_outs` 分别在整页读入和脏页写回成功后增加。
- `swap_requests` 按提交的交换请求计数。无 I/O 错误时，当前内核满足 `swap_requests = page_ins + dirty_outs - 15 × groups`。历史单页实验中 `groups` 为零。

输入 `halt` 回到 Ubuntu，执行 `make test` 可自动核对返回值和计数关系，并验证重启后的持久化。回归使用计数关系，而没有把这次观测的 51 或 24 写死。[自动测试](user/tests/host/smoke.py)

## 顺序缺页与 64 KiB 成组换入

用户数据上限为 1 MiB，每个进程有 32 个 4 KiB 可换页槽。一次 64 KiB 成组换入占 16 个槽，对应 16 条普通 Sv39 页表项。每个页都可以由 Clock 单独回收。

同一进程连续 4 个小页缺页后，如果下一次缺页位于 64 KiB 边界，且候选区间完整位于数据段、各页未驻留、空槽足够并存在连续物理块，内核就向 VirtIO 发出一次 64 KiB 读请求。读取成功后发布映射，失败时释放整块并回退到单页。

运行 `make test` 会启动两个顺序访问进程和一个稀疏访问进程。程序越过驻留预算，验证各自写入的数据并返回 37。`groups` 是成功读入的组数，`group_fallbacks` 是未能按组处理的候选数。正常磁盘路径下，换页请求数等于读入页数加脏页写回数，再减去每组节省的 15 次请求。前文 600 → 75 来自扩展前的旧负载。

同一份混合负载、同样的 128 KiB 进程预算下，禁用成组换入时两轮均记录 387 次缺页、579 次请求，启用时均为 357 次缺页、549 次请求。两组均读入 387 页、写回 192 页。本次比较以计数为准。

数据镜像至少为 16 MiB。交互启动时扩展较小的旧镜像，文件系统仍使用原有的低位扇区。自动测试使用独立的临时镜像。

## 逐文件索引

每行链接都指向当前工作树中的文件。构建后出现的 build/ 保存内核 ELF、用户 ELF、启动归档及中间产物；要修改实现，从下面相应的源码进入。

### 仓库根目录

| 文件 | 职责与阅读提示 |
|---|---|
| [.editorconfig](.editorconfig) | 约定编辑器的缩进和换行格式。 |
| [.gitattributes](.gitattributes) | 控制 Git 对不同文件的属性和换行处理。 |
| [.gitignore](.gitignore) | 列出 Git 应忽略的构建产物等路径。 |
| [Makefile](Makefile) | 从源码生成内核、用户 ELF 和启动归档，并提供运行、测试及调试目标。 |
| [README.md](README.md) | 项目入口，包含启动步骤、代码走读和本文件索引。 |

### VS Code 工作区

| 文件 | 职责与阅读提示 |
|---|---|
| [.vscode/extensions.json](.vscode/extensions.json) | 列出团队工作区推荐安装的 VS Code 扩展。 |
| [.vscode/launch.json](.vscode/launch.json) | 定义 VS Code 调试会话，供调试器连接目标。 |
| [.vscode/settings.json](.vscode/settings.json) | 保存工作区级编辑器配置，远程打开项目时生效。 |
| [.vscode/tasks.json](.vscode/tasks.json) | 把构建或运行命令注册成 VS Code 任务。 |

### 内核实现、平台和驱动

从 `kernel/main.c` 进入内核初始化。内存管理在 `kernel/mm/`，进程与调度在 `kernel/proc/`，文件系统在 `kernel/fs/`，ELF 装载在 `kernel/loader/`。模块头文件在 `kernel/include/` 下按相同职责组织。

| 文件 | 职责与阅读提示 |
|---|---|
| [kernel/arch/riscv/context_switch.S](kernel/arch/riscv/context_switch.S) | 实现底层上下文切换，供核对寄存器保存布局。 |
| [kernel/arch/riscv/kernel.ld](kernel/arch/riscv/kernel.ld) | 内核链接脚本，规定入口和各段在内存中的排列。 |
| [kernel/arch/riscv/mtimer.S](kernel/arch/riscv/mtimer.S) | 机器态定时器入口，支持产生调度所用的时钟事件。 |
| [kernel/arch/riscv/trap.c](kernel/arch/riscv/trap.c) | 解释陷入原因，处理或分派中断和同步异常。 |
| [kernel/arch/riscv/trap_entry.S](kernel/arch/riscv/trap_entry.S) | 异常入口的汇编代码，在进入 C 处理函数前保存寄存器并在返回时恢复。 |
| [kernel/arch/riscv/user_entry.S](kernel/arch/riscv/user_entry.S) | 执行进入用户态及用户上下文保存、恢复所需的汇编操作。 |
| [kernel/boot/entry.S](kernel/boot/entry.S) | CPU 进入内核的汇编入口，准备启动所需环境并移交 C 代码。 |
| [kernel/boot/info.c](kernel/boot/info.c) | 定义启动信息对象，供早期启动与后续内核初始化共享。 |
| [kernel/boot/start.c](kernel/boot/start.c) | 早期启动代码，设置进入主管态内核所需的机器状态。 |
| [kernel/console/commands.c](kernel/console/commands.c) | 解析内核监视器命令，将 run、test、halt 等输入分派给对应子系统。 |
| [kernel/console/console.c](kernel/console/console.c) | 内核控制台字符输入输出，连接上层监视器与底层串口。 |
| [kernel/loader/diskelf.c](kernel/loader/diskelf.c) | 从程序归档寻找目标文件，检查 ELF 头并装载可执行段。 |
| [kernel/drivers/block/virtio.c](kernel/drivers/block/virtio.c) | 驱动 VirtIO 块设备，向程序装载、换页和文件存储提供扇区访问。 |
| [kernel/drivers/serial/uart16550.c](kernel/drivers/serial/uart16550.c) | 操作 16550 串口寄存器，供控制台发送和接收字符。 |
| [kernel/lib/string.c](kernel/lib/string.c) | 实现独立内核环境中的内存复制、清零和字符串操作。 |
| [kernel/main.c](kernel/main.c) | kernel_main 汇集各子系统初始化，启动后进入内核监视器。 |
| [kernel/mm/page.c](kernel/mm/page.c) | 管理物理页的分配与回收，同时处理连续的 64 KiB 分配块。 |
| [kernel/lib/panic.c](kernel/lib/panic.c) | 处理无法继续执行的内核错误，输出诊断信息。 |
| [kernel/platform/qemu_virt/power.c](kernel/platform/qemu_virt/power.c) | 操作 QEMU virt 平台的电源设备，完成关机等平台操作。 |
| [kernel/console/printk.c](kernel/console/printk.c) | 把格式化的内核消息送到控制台；启动日志和调试输出可从这里跟踪。 |
| [kernel/proc/process.c](kernel/proc/process.c) | 保存进程状态，在就绪进程间轮转，处理用户系统调用、阻塞与退出。 |
| [kernel/fs/ramfs.c](kernel/fs/ramfs.c) | 提供文件查找、读写和持久化；用户按文件名访问的数据经过这里。 |
| [kernel/debug/selftest.c](kernel/debug/selftest.c) | 执行内核自检；修改分配器或用户态支持后可用监视器 test 驱动检查。 |
| [kernel/lib/spinlock.c](kernel/lib/spinlock.c) | 实现自旋锁，为内核共享状态提供互斥访问。 |
| [kernel/compat/stubs.c](kernel/compat/stubs.c) | 保留早期骨架的占位实现。阅读当前进程调度从 process.c 的 run_tasks 开始。 |
| [kernel/mm/vm.c](kernel/mm/vm.c) | 建立 Sv39 地址映射与访问权限，装配用户地址空间，并处理可换页数据。 |

### 内核头文件

| 文件 | 职责与阅读提示 |
|---|---|
| [kernel/include/arch/riscv/context.h](kernel/include/arch/riscv/context.h) | 定义切换时保存的 CPU 上下文，与上下文切换汇编配套。 |
| [kernel/include/arch/riscv/csr.h](kernel/include/arch/riscv/csr.h) | 封装 RISC-V 控制状态寄存器的访问及相关位定义。 |
| [kernel/include/arch/riscv/trap.h](kernel/include/arch/riscv/trap.h) | 定义异常现场和处理接口，配合 trap.c 与 trap_entry.S 阅读。 |
| [kernel/include/arch/riscv/trap_offsets.h](kernel/include/arch/riscv/trap_offsets.h) | 约定异常现场各寄存器的偏移，使汇编与 C 使用一致的布局。 |
| [kernel/include/boot/info.h](kernel/include/boot/info.h) | 定义启动信息结构，与 boot/info.c 中的实例配套。 |
| [kernel/include/drivers/uart.h](kernel/include/drivers/uart.h) | 声明串口驱动接口，供控制台调用。 |
| [kernel/include/kernel/compiler.h](kernel/include/kernel/compiler.h) | 封装编译器相关宏，供底层代码表达编译属性。 |
| [kernel/include/kernel/config.h](kernel/include/kernel/config.h) | 集中定义内核构建和运行配置常量。 |
| [kernel/include/console/console.h](kernel/include/console/console.h) | 声明控制台字符输入输出接口。 |
| [kernel/include/kernel/error.h](kernel/include/kernel/error.h) | 定义跨模块使用的内核错误码。 |
| [kernel/include/kernel/main.h](kernel/include/kernel/main.h) | 声明内核主入口，连接早期引导与内核初始化。 |
| [kernel/include/console/monitor.h](kernel/include/console/monitor.h) | 声明内核监视器接口，供启动代码进入交互循环。 |
| [kernel/include/lib/panic.h](kernel/include/lib/panic.h) | 声明致命错误处理和断言接口。 |
| [kernel/include/console/printk.h](kernel/include/console/printk.h) | 声明格式化内核输出接口。 |
| [kernel/include/proc/process.h](kernel/include/proc/process.h) | 声明进程管理和运行相关接口，连接调度、装载和陷入路径。 |
| [kernel/include/debug/selftest.h](kernel/include/debug/selftest.h) | 声明内核自测入口，供监视器调用。 |
| [kernel/include/lib/spinlock.h](kernel/include/lib/spinlock.h) | 声明自旋锁类型及加锁解锁接口。 |
| [kernel/include/compat/stubs.h](kernel/include/compat/stubs.h) | 汇集骨架接口和系统调用编号，查用户 ecall 的编号可从这里开始。 |
| [kernel/include/kernel/types.h](kernel/include/kernel/types.h) | 定义内核共用的基础数据类型。 |
| [kernel/include/lib/string.h](kernel/include/lib/string.h) | 声明内核可用的字符串及内存操作。 |
| [kernel/include/mm/page.h](kernel/include/mm/page.h) | 声明物理页和连续块分配接口，调用者由此申请或释放内存。 |
| [kernel/include/mm/vm.h](kernel/include/mm/vm.h) | 声明虚拟内存和地址空间接口，供内核其他模块使用。 |
| [kernel/include/platform/power.h](kernel/include/platform/power.h) | 声明平台电源控制接口，供监视器关机等路径使用。 |
| [kernel/include/platform/qemu_virt.h](kernel/include/platform/qemu_virt.h) | 描述模拟机硬件布局和设备地址，供平台代码和驱动寻址。 |

### 用户程序

| 文件 | 职责与阅读提示 |
|---|---|
| [user/counter.S](user/tests/guest/counter.S) | 读写持久化计数，供回归测试判断第二次启动是否读回第一次的数据。 |
| [user/diskhello.S](user/tests/guest/diskhello.S) | 单独链接的磁盘示例，用于跟踪按文件名装入 ELF 的完整过程。 |
| [user/hello.S](user/hello.S) | 随内核编入的用户示例和测试任务，用来观察 ecall、调度及退出。 |
| [user/memory.c](user/tests/guest/memory.c) | 并发内存测试，让子进程跨多个页写入并校验各自的数据，覆盖换出和换回。 |
| [user/memory.ld](user/memory.ld) | 内存测试程序专用链接布局，用于构造其代码段和可写数据区域。 |
| [user/shell.S](user/shell.S) | 用户态交互程序，读取串口输入并通过系统调用执行命令或启动子进程。 |
| [user/user.ld](user/user.ld) | 普通用户 ELF 的链接脚本，指定入口和用户虚拟地址布局。 |

### 测试与环境检查

| 文件 | 职责与阅读提示 |
|---|---|
| [tests/check-env.sh](tests/check-env.sh) | 检查开发环境中构建和运行需要的工具。 |
| [tests/smoke.py](user/tests/host/smoke.py) | 从 Ubuntu 驱动 QEMU 串口，发送命令、匹配预期输出并验证第二次启动的数据。 |

## 来源与 AI 辅助记录

### 初始骨架

本工程的初始骨架由 Codex 按用户要求生成，提供独立目录、启动代码、基础驱动、物理页管理、异常处理、模块接口、构建配置、测试和说明文档。

没有将课程仓库或 xv6 的源代码复制进本工程。用户提供的课程仓库用于了解既有开发环境与课程路线；实际硬件接口依据 RISC-V / QEMU 约定编写。

AI 生成内容应由参赛者阅读、验证并持续维护。本文件只记录初始辅助来源，不代表组委会已认可使用范围。

### 技术资料

- QEMU RISC-V virt 平台说明：<https://www.qemu.org/docs/master/system/riscv/virt.html>
- RISC-V 官方规范入口：<https://riscv.org/specifications/>
- VS Code Remote-SSH：<https://code.visualstudio.com/docs/remote/ssh>
- VS Code C/C++ 调试配置：<https://code.visualstudio.com/docs/cpp/launch-json-reference>
- 用户提供的课程实验说明：<https://gitee.com/liu-yan-0221/ecnu-oslab-2026-task>

### 后续由你补充

| 日期 | 模块 | 参考/AI 工具 | 辅助内容 | 本人修改和验证 |
|---|---|---|---|---|
| 初始导入 | 骨架工程 | Codex | 项目结构、可启动基础实现和教程 | 在自己的 Ubuntu 执行 make test，并逐模块理解 |

如引入其他项目代码，请单独记录许可、原作者、具体文件和修改范围。工程最终许可证由项目所有者结合实际引入材料选择；这里没有替你指定整个比赛作品的许可证。

## try2 实现借鉴与性能验证

以完整测试合并提交 `882b54990cfd45c56429dfb4e0f8801a487b6982` 为基线，`try2` 对照固定在 `246b2205529a7592dae7b484b7b60d51fdc2076e`。建议合回 `d9dff78` 的文件提交优化，并保留配套测试。收益集中在同步写入、创建和含写操作的混合负载。

### 选择与实现

基线 `make test TEST_REPEAT=2` 六个套件通过。随后单跑 `make test-fs TEST_REPEAT=1` 定位，8 个小文件上各 1,024 次调用的均值为 1 KiB 写 712.94 µs、读 8.41 µs，64 B 写 582.40 µs、读 5.92 µs。热读从内存取数，两种尺寸的写都要提交完整副本。优先验证的假设是减少一次串行设备等待可以降低同步写延迟。[定位逐项数据](user/tests/results/try1-payload/focus.csv)

| 采用的机制 | 借鉴来源和适配方式 | 保留的行为与验证 |
| --- | --- | --- |
| 合并非活动副本的两个连续数据扇区 | `try2` 提交 `ae131ce` 的 `kernel/drivers/block/virtio.c:data_write_many` 按扇区数批量写。本分支适配重写，在同文件增加固定 1,024 B 的 `data_write_pair`，在 `kernel/include/compat/stubs.h` 声明，由 `kernel/fs/ramfs.c:persist` 调用。复用 `try1` 已有按字节计数的 `transfer`。 | 每次提交从三个请求降到两个。旧格式、双副本、代数、根目录 16 槽、1 KiB 上限和内存热读路径均保留。数据请求成功后才写元数据，两者成功后才发布内存版本。两套完整回归、双向重启和下表的同负载写入共同验证。 |

### 未采用的候选项

- **子目录**。在 `try2` 的 `kernel/fs/ramfs.c`，路径遍历依赖持久化目录项和块缓存。`try1` 从内存槽按完整根路径查找。这次保留后者；四文件轮读的六轮实测见下表。
- **seek**。`file_seek` 可以在现有文件长度内重新定位，是独立的接口能力。共同用例从偏移零开始，没有衡量它的应用收益。
- **unlink**。`vfs_unlink` 会修改父目录并释放节点。移植还需定义已打开句柄与槽复用的语义。共同负载没有删除操作，收益未证实。
- **64 KiB 文件**。`183f92d` 引入每槽 16 个 4 KiB 块。按 `try2` 当前布局，16 槽占用扇区 1152–3199。按 `try1` 的 `kernel/include/mm/vm.h`，交换区从 128 起，每进程 256 页、每页 8 扇区；仅槽 0 的第 128 页就从 1152 开始。文件系统魔数也由末字节 `31` 变为 `33`（十六进制），元数据结构不同。保留旧布局；本分支没有引入或验证 64 KiB 边界、子目录操作或删除能力。
- **换页与通用块 I/O**。`try1` 已有 `swap_transfer_page`、`swap_read_block` 和 `swap_zero_range`，设备层已有多扇区传输。此次只调整文件提交调用点及其固定长度入口，保留换页与调度策略。内存、调度、裸盘均运行完整回归；这些模块的性能收益未证实。

### 六轮交替测量

QEMU 5.1.0，RISC-V `virt`、单核、128 MiB、数据盘 `cache=writethrough`。每个版本的每个用例独立启动，使用新的 16 MiB 临时数据镜像。比较器核对三个版本的共同来宾 ELF 哈希，每轮轮转版本起点，偶数轮反转用例顺序。整文件用例在四个文件间轮换，512 次写和 512 次读分别累计系统调用时间，每次读取逐字节校验。混合端到端速率和分项调用延迟各按自己的计时边界统计。[逐轮 CSV，含内核与来宾哈希](user/tests/results/try1-payload/rounds.csv)

下表为中位数 [最小值, 最大值]。百分比是实验版中位数相对 `try1` 的变化，末列按同轮有利方向计数。ms 和 µs/op 越低越好，ops/s 越高越好。

| 指标 | try1 | 实验版 | try2 | 变化 | 实验版占优 |
| --- | ---: | ---: | ---: | ---: | ---: |
| `fs_write` (ms) | 309.53 [302.15, 405.85] | 211.50 [198.43, 216.57] | 237.10 [222.90, 248.92] | -31.7% | 6/6 |
| `fs_read` (ms) | 4.08 [3.78, 4.47] | 3.85 [3.36, 4.70] | 33.00 [32.10, 40.40] | -5.5% | 4/6 |
| `fs_create` (ops/s) | 984 [759, 1079] | 1409 [1311, 1500] | 1319 [1277, 1609] | +43.3% | 6/6 |
| `fs_openhit` (ops/s) | 153785 [148414, 169016] | 168085 [151538, 176558] | 137091 [127135, 146127] | +9.3% | 5/6 |
| `fs_openmiss` (ops/s) | 151086 [131205, 160844] | 153770 [146646, 169363] | 132529 [119892, 142056] | +1.8% | 3/6 |
| `fs_mixed` (ops/s) | 5129 [4340, 5978] | 7884 [6740, 8786] | 5789 [5478, 6349] | +53.7% | 6/6 |
| `fs_mixed_read64` (us/op) | 7.25 [6.73, 8.39] | 6.97 [6.34, 7.33] | 41.69 [38.24, 44.06] | -3.9% | 4/6 |
| `fs_mixed_read1024` (us/op) | 8.76 [7.87, 9.14] | 8.25 [7.63, 9.04] | 41.36 [36.92, 42.97] | -5.8% | 4/6 |
| `fs_mixed_write64` (us/op) | 700.40 [590.80, 817.89] | 427.86 [392.88, 510.76] | 468.38 [429.22, 508.22] | -38.9% | 6/6 |
| `fs_mixed_write1024` (us/op) | 684.20 [580.96, 832.34] | 423.38 [364.68, 500.93] | 458.95 [416.08, 479.48] | -38.1% | 6/6 |

十个指标中没有中位数向不利方向变化。1 KiB 轮读有两轮较慢，最慢 4.70 ms 超过基线最慢的 4.47 ms；命中查找一轮、缺失查找三轮、两种混合读各两轮较慢。读和查找的区间重叠，性能提升未证实。六轮中，整文件写、创建、两种混合写及混合总吞吐始终占优。创建每轮只计八次，不据此推断尾延迟。

[基线完整回归](user/tests/results/try1-payload/baseline.log) · [实验版完整回归](user/tests/results/try1-payload/opt-regression.log) · [基线文件专项](user/tests/results/try1-payload/fs-focus.log) · [三方对照日志](user/tests/results/try1-payload/compare.log) · [跨版本重启](user/tests/results/try1-payload/reboot.log)。跨版本测试在新临时盘上让首个内核写入计数 1，关机后另一内核读回并更新为 2，两个方向分别验证。覆盖正常关机重启；突然断电恢复未测。

### 复现

在已有实验分支的仓库根目录执行。工作树、构建产物、数据镜像与现有工作区隔离。比较器会拒绝覆盖已有 CSV。

```sh
git fetch origin refs/heads/try1:refs/remotes/origin/try1 refs/heads/try2:refs/remotes/origin/try2 \
  refs/heads/perf/try1-integrate-try2:refs/remotes/origin/perf/try1-integrate-try2
run=$(mktemp -d)
git worktree add --detach "$run/base" 882b549
git worktree add --detach "$run/opt" 89ab2c3
git worktree add --detach "$run/try2" 246b220
make -C "$run/base" test TEST_REPEAT=2
make -C "$run/base" test-fs TEST_REPEAT=1
make -C "$run/opt" test TEST_REPEAT=2
for v in base opt try2; do make -C "$run/$v" build-compare-all || exit 1; done
cd "$run/opt"
python3 user/tests/host/compare_all.py --area filesystem --repeat 6 \
  --target try1=../base/build-compare/kernel.elf --target opt=build-compare/kernel.elf \
  --target try2=../try2/build-compare/kernel.elf --csv ../rounds.csv
python3 user/tests/host/fs_reboot_compat.py ../base/build/kernel.elf build/kernel.elf
```

上述命令假定 GitHub 远端名为 `origin`。本次运行机上 GitHub 远端名为 `github`。

### 后续实验：缩短同一程序的重复启动时间

上一轮实验分支 `89ab2c3` 的进程专项中，按 1、3、7 个子进程分批执行的 88 次创建与回收合计约 108.5 ms。检查 `kernel/loader/diskelf.c:lookup` 发现，每次启动都从第一个 USTAR 头开始进行同步块读取，即使刚刚找到过同名普通文件。此次在本分支独立实现，只保存最近一次校验通过的文件名、起始扇区和长度。命中时复用位置；未命中继续按原路径扫描。每次仍读取 ELF、检查段边界并建立新进程。该缓存限于本次启动中的只读启动卷，重复启动不同名字时可能一直未命中。

实际内核改动为 `b361c7f`。新内核运行 `make test TEST_REPEAT=2` 后，六个套件全部通过，覆盖损坏或缺失 ELF 的错误返回、进程退出与槽位回收。随后用 QEMU virt、128 MiB、单核，在原始 `try1`、上一版、候选版之间轮转起点，对进程与文件负载各跑六轮。每个用例独立启动并创建新盘，同名来宾 ELF 由测试器逐字节哈希核对。进程创建一列是每次系统调用的平均时间，每轮按该轮的实际调用数计算，再取六轮中位数。分批总时间同时包含创建、执行与回收。

中位数 [最小值, 最大值] 如下。`batch` 是同一档全部八批的时间，`spawn` 和 `wait` 是每次调用时间。

| 指标 | 原始 try1 | 上一版 | 本轮 | 相对上一版 | 同轮占优 |
| --- | ---: | ---: | ---: | ---: | ---: |
| `proc_batch1` (ms) | 7.17 [6.48, 7.58] | 7.61 [5.55, 8.07] | 3.44 [3.06, 6.09] | -54.8% | 6/6 |
| `proc_spawn1` (us/op) | 832.27 [751.79, 883.81] | 886.68 [642.59, 941.20] | 360.22 [323.01, 699.99] | -59.37% | 6/6 |
| `proc_wait1` (us/op) | 49.81 [45.33, 85.67] | 50.06 [42.31, 54.54] | 50.48 [47.31, 57.54] | 0.85% | 2/6 |
| `proc_batch3` (ms) | 18.77 [17.14, 20.38] | 18.20 [17.49, 19.29] | 7.02 [6.29, 7.94] | -61.43% | 6/6 |
| `proc_spawn3` (us/op) | 746.94 [683.51, 811.06] | 722.59 [691.80, 763.70] | 256.52 [223.13, 289.69] | -64.5% | 6/6 |
| `proc_wait3` (us/op) | 33.90 [29.66, 36.69] | 34.33 [30.45, 49.52] | 37.16 [34.72, 41.85] | 8.25% | 2/6 |
| `proc_batch7` (ms) | 41.48 [39.15, 45.56] | 42.53 [41.18, 44.02] | 15.04 [13.96, 16.58] | -64.65% | 6/6 |
| `proc_spawn7` (us/op) | 712.39 [667.63, 784.73] | 728.51 [715.92, 756.41] | 235.51 [216.66, 266.14] | -67.67% | 6/6 |
| `proc_wait7` (us/op) | 28.59 [21.35, 30.94] | 28.59 [18.98, 35.29] | 32.81 [29.25, 36.02] | 14.74% | 1/6 |
| `fs_write` (ms) | 340.46 [313.43, 382.19] | 223.19 [198.89, 249.32] | 206.52 [195.65, 240.83] | -7.47% | 5/6 |
| `fs_read` (ms) | 3.83 [3.44, 3.97] | 3.89 [3.48, 4.17] | 3.71 [3.28, 4.06] | -4.5% | 5/6 |
| `fs_mixed` (ops/s) | 5740.54 [5573.47, 6299.88] | 8423.57 [7656.83, 8805.56] | 8261.53 [8044.31, 8690.88] | -1.92% | 3/6 |

三档创建延迟及各档八批总耗时均在 6/6 轮优于上一版。七子进程档每次 `wait` 中位数从 28.59 增至 32.81 µs（5/6 轮较慢），但八批从创建到回收的总时间从 42.53 降至 15.04 ms。`wait` 包含等待子进程结束，创建时序变化也会改变这段时间；未单独证明回收代码变慢。单、三子进程档 `wait` 中位数也分别上升 0.85%、8.25%。文件混合吞吐下降 1.92%（3/6 轮较慢），创建文件吞吐下降 2.61%，混合读 1 KiB、混合写 1 KiB 调用耗时分别上升 3.43%、0.14%。这些文件指标的范围重叠，文件路径的新增收益或持续退化未证实。建议合入装载器改动，适用场景是重复启动同一 ELF；首次启动及持续切换不同程序的收益未单独测量。

[逐轮 CSV](user/tests/results/try1-loader/rounds.csv) · [各指标中位数、最小值、最大值和同轮胜数](user/tests/results/try1-loader/summary.csv) · [完整回归日志](user/tests/results/try1-loader/regression.log) · [交替运行日志](user/tests/results/try1-loader/compare.log)

复现时，在已取得本分支历史的仓库内执行以下命令。此实验使用本分支新增的 `prev` 标签区分上一版。

```sh
run=$(mktemp -d)
git worktree add --detach "$run/base" 882b549
git worktree add --detach "$run/prev" 89ab2c3
git worktree add --detach "$run/candidate" b361c7f
make -C "$run/candidate" test TEST_REPEAT=2
for v in base prev candidate; do make -C "$run/$v" build-compare-all || exit 1; done
cd "$run/candidate"
python3 user/tests/host/compare_all.py --area process --area filesystem --repeat 6 \
  --target try1=../base/build-compare/kernel.elf --target prev=../prev/build-compare/kernel.elf \
  --target opt=build-compare/kernel.elf --csv ../rounds.csv
```
