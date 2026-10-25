# 用户程序（待实现）
当前 monitor 是 S-mode 内核中的调试命令循环，并非用户态 shell。
完成独立页表、U-mode trap 入口、ELF 装载和系统调用后，再加入用户程序。
后续建议拆分为 lib/（用户库）、init/（首个进程）、shell/（用户 shell）、tests/。
不要把 Linux 宿主机程序误当作运行在本内核中的用户程序。
