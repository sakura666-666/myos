# EastOS：操作系统原理赛比赛内核骨架

这是独立于课程仓库的比赛项目起点。目标平台是 **RISC-V 64 位 / QEMU virt / 128 MiB 内存**，开发环境为你已有的 Ubuntu 22.04 虚拟机。

先看 [复制到虚拟机并用 VS Code 打开](docs/00-上传与VSCode.md)，再看 [快速开始](docs/01-快速开始.md)。

## 当前能做什么

- 自己的汇编入口清零 BSS、建立启动栈，进入 C 代码。
- 自己配置 PMP 和异常委托，从 M-mode 进入 S-mode；不依赖 OpenSBI。
- UART 串口输出、简单格式化打印、轮询输入。
- 按 4 KiB 分配/回收物理页，分配时清零，检查非法/重复释放。
- S-mode 异常上下文保存、断点异常处理与返回；其他异常打印诊断并停止。
- 启动自检、内核调试命令、QEMU 自动冒烟测试。
- 一条 `make` 编译，`make run` 启动，`make test` 自动检查。
- VS Code 构建任务和 GDB 连接配置。

## 尚未实现

Sv39 分页、堆分配器、时钟/外部中断、用户态陷阱入口、进程创建和调度、系统调用服务、磁盘驱动、文件系统、用户程序都还需要后续开发。相关文件已分目录预留，接口返回 `-K_ENOSYS`，不会将空实现报告为成功。

当前是**一个工作 hart、关闭中断、关闭分页的内核骨架**。命令行是 S-mode 内核 monitor，不是用户态 shell。上下文切换汇编虽已提供，尚未由调度器接入。

## 文件布局

```text
eastos/
├── Makefile                       构建、运行、测试、调试入口
├── boot/
│   ├── entry.S                    汇编入口、BSS 清零、启动栈
│   ├── start.c                    M-mode 初始化和进入 S-mode
│   └── info.c                     保存启动 hart 和 DTB 地址
├── arch/riscv/
│   ├── kernel.ld                  ELF 链接布局
│   ├── trap_entry.S               陷阱现场保存/恢复
│   ├── trap.c                     异常分发与诊断
│   └── context_switch.S           被调用者保存寄存器切换
├── platform/qemu_virt/
│   └── power.c                    QEMU 关机
├── drivers/
│   ├── serial/uart16550.c          串口驱动
│   ├── timer/timer.c               定时器接口，待实现
│   └── block/virtio_blk.c          块设备接口，待实现
├── kernel/
│   ├── init/main.c                按依赖顺序初始化内核
│   ├── console/console.c          控制台抽象
│   ├── console/printk.c           格式化输出
│   ├── debug/panic.c              致命错误和断言
│   ├── debug/selftest.c           物理页与基础库自检
│   ├── sync/spinlock.c            带中断状态保存的自旋锁
│   ├── mm/page.c                  物理页管理
│   ├── mm/vm.c                    虚拟内存接口，待实现
│   ├── proc/process.c             进程接口，待实现
│   ├── proc/scheduler.c           调度接口，待实现
│   ├── syscall/dispatch.c         系统调用接口，待实现
│   ├── fs/vfs.c                   文件系统接口，待实现
│   └── monitor/commands.c         内核调试命令
├── include/
│   ├── boot/                      启动信息
│   ├── arch/riscv/                CSR、上下文、陷阱布局
│   ├── platform/                  平台地址和关机接口
│   ├── drivers/                   串口、定时器、磁盘接口
│   ├── kernel/                    类型、配置、打印、锁等公共接口
│   ├── mm/                        物理页、虚拟内存接口
│   ├── proc/                      PCB 和调度接口
│   ├── syscall/                   系统调用编号和接口
│   ├── fs/                        VFS 接口
│   └── lib/                       字符串和内存函数接口
├── lib/string.c                   不依赖 libc 的基础函数
├── user/                          后续用户态程序位置
├── tools/                         后续宿主机镜像工具位置
├── scripts/check-env.sh            检查已有工具，不安装/升级
├── tests/smoke.py                  自动启动 QEMU 验证骨架
├── .vscode/                       构建、运行和调试配置
└── docs/                          操作教程、架构和开发模板
```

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
