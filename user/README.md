# 内置用户程序

hello.S 在 U-mode 运行，通过 EastOS 的 write 和 exit 系统调用打印并退出。当前每次运行一个内置镜像。代码页可读可执行，栈页可读写，两者之间有未映射的保护页。

运行 make test，检查 hello EastOS 和 [user] PASS。测试还会尝试写入只读代码页，核对页故障原因、地址和指令位置，并在退出后检查空闲页数恢复。
