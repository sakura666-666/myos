# EastOS 三版四方面同负载对照

这不是把三种内核合为一种。三个测试分支分别基于原版 main `07b726e`、try1 `eab4988`、try2 `cf62a52`，保留各自的内存、调度、文件和设备策略。准备三份独立工作目录，不能把不同版文件系统挂到同一块已有数据盘。

单独运行某版：

~~~bash
make test                      # 保留原有回归
make test-compare-all TEST_REPEAT=5
~~~

一次比较三版（分别 checkout `tests/compare-all-main`、`tests/compare-all-try1`、`tests/compare-all-try2` 到 main-bench、try1-bench、try2-bench；各自运行 `make build-compare-all` 后，在 main-bench 下执行）：

~~~bash
python3 user/tests/host/compare_all.py --repeat 5 \
  --target main=build-compare/kernel.elf \
  --target try1=../try1-bench/build-compare/kernel.elf \
  --target try2=../try2-bench/build-compare/kernel.elf
~~~

可用 `--area memory`、`--area process`、`--area filesystem`、`--area disk` 指定一个或多个模块；`--csv 路径` 保存 CSV，不覆盖已有文件。运行前对所有同名来宾 ELF 做 SHA-256 核对，用一种 QEMU 单核、128 MiB 配置；每种用例与版本都是一次独立启动，轮间转动版本顺序。正常用例用新的 16 MiB 数据盘；裸盘只接新建的有严格标记的 64 MiB 临时盘。

| 方面 | 三版做同一件事 | 不从本测试推出什么 |
| --- | --- | --- |
| 内存 | 2 页预热后常驻对照（16,384 次触碰）；12 页顺序与确定乱序（各 1,536 次） | 三版默认驻留预算为 3／32／3，12 页表现不能归因为批量换入；页组预读单项需另测 |
| 进程 | 1／3／7 批量启动和 wait；七进程 896 次主动让出，三批 CPU 固定工作量，满槽后回收再创建 | 不是异优先级或多核；wait 墙钟可含子进程运行，最大间隔不是纯上下文切换 |
| 文件系统 | 四文件 1 KiB 定量读写；八文件创建、查找命中与未命中；64 B／1 KiB 混合（75% 读） | 不用 try2 独有的 64 KiB 文件、目录或 seek 和不支持的版本硬比。热读非裸盘读 |
| 裸盘 | 512 B、QD=1，顺序和随机各 2,048 读＋2,048 写，4,096 槽 75/25 混合八窗；读回按字校验 | 512 B 是 main 驱动的共同请求尺寸，不以此判断 4 KiB／64 KiB 的传输优化、较深队列、多盘及 RAID |

### 磁盘比较构建如何与日常内核隔离

`build-compare/` 中显式开启 `EASTOS_COMPARE_RAW`，仅加入相同的块设备基准命令和只读容量查询；仍调用各版原有 `data_read` 和 `block_write` 实现。普通 `make` 默认不编入这些探针。临时盘标记位于扇区 65535，所有测试读写被限制在后 32 MiB 的 [65536,131072)；容量和整个标记扇区必须都匹配。不得在日常盘上伪造标记。签名防误触，不代表文件系统和生产镜像可以被任意共享。

### 时间分母

- 内存为来宾整个计时循环，包含访存、异常处理和读取校验；预热和程序加载不计。
- 进程创建为 `spawn` 系统调用往返，含 ELF 装载。批次墙钟含作为父进程的等待；主动让出是次数固定的整批用时，不是实际跨 PID 次数或汇编切换微秒数。
- 文件单项为对应调用的时间和；混合墙钟额外含打开、关闭和内容处理。打开查找失败 ENOENT 为预期负载。
- 裸盘方向 IOPS 以该方向请求累计计时为分母，合计 IOPS 以整个阶段墙钟为分母。P99／P99.9 字段为原始 tick 的区间，10 MHz 下除以 10 得 μs；单窗样本少时不能把最大值当稳定尾分位。
- 逐轮 CSV 中 `kind=summary` 是同一指标的比较行，`kind=detail` 是分窗或逐进程。混合总行与各窗不可重复求和。旧内核未输出的原生换页计数不填零。

脚本只在数据长度、回读内容、预期退出值、阶段计数、磁盘窗口和确定性校验摘要一致时收录成绩。改动测试源后请重新构建三个版本，不能把不同载荷的数据混在同一表。
