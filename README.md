# EastOS：操作系统原理赛比赛内核骨架

这是独立于课程仓库的比赛项目起点。目标平台是 **RISC-V 64 位 / QEMU virt / 128 MiB 内存**，开发环境为你已有的 Ubuntu 22.04 虚拟机。

先看 [复制到虚拟机并用 VS Code 打开](docs/00-上传与VSCode.md)，再看 [快速开始](docs/01-快速开始.md)。

## 当前能做什么

- 内置用户程序通过 U-mode 的 write 和 exit 打印并退出。make test 同时检查只读页故障和内存回收。

- 自己的汇编入口清零 BSS、建立启动栈，进入 C 代码。
- 自己配置 PMP 和异常委托，从 M-mode 进入 S-mode；不依赖 OpenSBI。
- UART 串口输出、简单格式化打印、轮询输入。
- 按需分配 4 KiB 物理页或 64 KiB 对齐的连续物理块。小页优先使用已拆开的块，分配时清零，释放时检查地址和分配类型。
- S-mode 异常上下文保存、断点异常处理与返回；其他异常打印诊断并停止。
- 启动自检、内核调试命令、QEMU 自动冒烟测试。
- 一条 `make` 编译，`make run` 启动，`make test` 自动检查。
- VS Code 构建任务和 GDB 连接配置。

## 尚未实现

用户地址空间、堆分配器、时钟/外部中断、进程创建和调度、通用系统调用服务、磁盘驱动、文件系统、外部用户程序加载都还需要后续开发。预留接口统一放在 `kernel/stubs.c` 和 `include/kernel/stubs.h`，调用返回 `-K_ENOSYS`，不会将空实现报告为成功。

当前是**一个工作 hart、关闭中断、已启用 Sv39 内核分页的内核骨架**。命令行是 S-mode 内核 monitor，不是用户态 shell。上下文切换汇编虽已提供，尚未由调度器接入。

## 文件布局

| 路径 | 内容 |
| --- | --- |
| `boot/`、`arch/riscv/` | 启动入口、特权级切换、链接布局、陷阱处理 |
| `kernel/init/`、`kernel/mm/` | 内核初始化和物理页分配 |
| `kernel/console/`、`kernel/monitor/` | 控制台、格式化输出和调试命令 |
| `kernel/debug/`、`kernel/sync/` | 自检、断言和锁 |
| `drivers/serial/`、`platform/qemu_virt/` | UART 驱动和 QEMU 关机 |
| `include/`、`lib/` | 内核头文件和基础函数 |
| `kernel/stubs.c`、`include/kernel/stubs.h` | 时钟、进程、调度、系统调用、块设备和 VFS 的预留接口 |
| `Makefile`、`.vscode/`、`scripts/`、`tests/` | 构建、调试、环境检查和 QEMU 冒烟测试 |
| `docs/`、`user/`、`tools/` | 开发文档，以及用户程序和宿主机工具的说明 |

## 最短启动步骤

在 Ubuntu 中进入本项目根目录：

```bash
cd ~/competition/eastos
bash scripts/check-env.sh
make
make test
make run
```

看到 `eastos>` 后输入 `help`。输入 `halt` 退出模拟器。

无需 `sudo make`。不要把源文件复制到课程仓库，也不要从课程仓库调用本项目的构建命令。

## 后续阅读

- [上传与 VS Code](docs/00-上传与VSCode.md)
- [构建、运行和排错](docs/01-快速开始.md)
- [模块边界与启动路径](docs/02-架构与模块.md)
- [VS Code / GDB 调试](docs/03-调试.md)
- [比赛开发路线与过程记录](docs/04-开发路线.md)
- [设计文档模板](docs/设计文档模板.md)
- [开发日志模板](docs/开发日志模板.md)
- [来源和 AI 辅助记录](docs/05-来源与AI辅助.md)

EastOS 是临时项目名，可以在 `include/kernel/config.h` 中改显示名称。

## 当前可运行的单核功能

在 Ubuntu 项目根目录执行 `make test` 可启动 QEMU 完成回归。用 `make run` 进入监视器，输入 `run hello` 运行内置用户程序并查看退出码，`test` 重跑自测，`halt` 关机。

QEMU virt 的机器定时器每 10 ms 转发一次中断。用户任务按轮转顺序运行，共享只读代码，各自保留寄存器、栈页和四个普通文件描述符。单层 RAM 文件系统按名称线性查找，最多 16 个文件，每个 1024 字节，关机后清空。自测覆盖时钟抢占、主动让出、退出回收以及用户态文件写入、关闭、重开和读取。

## 从磁盘运行 ELF

执行 make run 后，在 eastos> 输入 run diskhello.elf。程序从只读 VirtIO 磁盘上的 USTAR 根目录加载，输出 hello from ELF，退出码为 7。make 独立编译 apps/diskhello.S，生成 build/diskhello.elf 并打包到 build/boot.tar。当前加载器接受静态 RV64 ELF64 的一个只读可执行段，段起始地址为 0x40000000，大小最多 4096 字节，用户栈由内核单独分配。运行时创建的文件仍保存在 RAM。make test 同时检查正常退出、文件缺失和截断的 ELF。
