# 复制到 Ubuntu，并使用现有 VS Code SSH 连接

你已有能打开课程项目的 Remote-SSH 连接，直接复用同一台虚拟机和同一个 SSH 主机。课程和比赛分别使用不同目录、不同窗口。

推荐布局：

```text
/home/mzf/
├── 你的课程项目原有目录/       不需要移动或修改
└── competition/
    └── eastos/                只存比赛项目
```

## 方法一：通过已连接的 VS Code 上传（推荐）

### 1. 新建比赛目录并打开独立窗口

在你已经 SSH 连接到 Ubuntu 的 VS Code 中，打开终端，执行：

```bash
mkdir -p ~/competition
code -n ~/competition
```

`code -n` 会请求打开新窗口。新窗口应仍连接同一台 Ubuntu；查看左下角是否显示 `SSH: 你的主机名`。旧窗口继续保留课程项目。

如果命令没有打开新窗口：先按 `Ctrl+Shift+N` 新建窗口，按 `F1`，选择 `Remote-SSH: Connect to Host...`，选你原来的 Ubuntu 主机，再通过“文件 → 打开文件夹”打开 `/home/mzf/competition`。

### 2. 上传压缩包

在 Windows 文件资源管理器找到本次提供的 `eastos.zip`，将它从文件资源管理器拖到新窗口**左侧资源管理器的文件列表区域**，等待上传完成。不要拖入代码编辑区域，否则可能只会打开本地文件。

确认新窗口左侧出现 `eastos.zip`。若此方式在你当前版本不可用，使用后面的 `scp` 方法。

### 3. 在 Ubuntu 解压

在这个远程窗口的终端执行：

```bash
cd ~/competition
ls -l eastos.zip
python3 -m zipfile -e eastos.zip .
code -r ~/competition/eastos
```

首次操作时，`~/competition/eastos` 应不存在。已有同名项目时先选择另一个父目录，避免将新骨架覆盖到已有开发文件上。

最后一个命令会在这个新窗口中打开真正的项目根目录，原来的课程窗口继续保留。进入后，左侧顶层应直接能看到 `Makefile`、`boot`、`kernel`、`include`，而不是只看到一个 `eastos` 子目录。

现在左下角应显示 SSH，标题会带有“EastOS 比赛内核”，即可远程修改比赛文件。

### 4. 确认终端位置

在新窗口终端执行：

```bash
pwd
ls
```

预期路径为 `/home/mzf/competition/eastos`，且列出 `Makefile`。后续本项目的所有 `make` 命令都在这里执行。

## 方法二：Windows PowerShell 用 scp 上传

如果喜欢命令行，可利用原来的 SSH 主机别名，不必再找 IP。别名就是 VS Code 执行“Connect to Host”时选择的名称，也可在本机 SSH 配置的 `Host` 行看到。

下面假设你的真实别名为 `ubuntu-vm`；**把它替换成已有连接的别名**。命令在 Windows PowerShell 中执行，不是在 Ubuntu 远程终端执行：

```powershell
scp "C:\Users\mzf\Documents\Codex\2026-10-25\wo\outputs\eastos.zip" ubuntu-vm:~/
```

如果将附件另存到其他位置，替换左侧的本地压缩包路径。使用 SSH 别名会沿用原配置中的用户、端口和密钥。

随后在已有的 Ubuntu 远程终端执行：

```bash
mkdir -p ~/competition
python3 -m zipfile -e ~/eastos.zip ~/competition
code -n ~/competition/eastos
```

使用 IP 而不使用别名时，格式是 `scp "本地路径" mzf@虚拟机IP:~/`；若原 SSH 配置使用非默认端口，需要另外带大写 `-P 端口`。

## 为什么两个项目不会混淆

- 两者只共用 Ubuntu 中的编译器、QEMU 等工具。
- 源代码、构建输出、配置和 Git 历史全部在各自目录中。
- 本项目编译产物只写入 `eastos/build/`。
- `.vscode/` 只放在本项目内，不修改你已有 SSH 配置或 VS Code 用户设置。
- 不需要把两个目录添加到一个多根工作区。

## 首次打开后的扩展

项目会推荐 Microsoft C/C++ 扩展。如果你已在这台 SSH 主机上安装，就直接复用。没有安装时，在扩展页选择“安装到 SSH: 你的主机”，用于代码导航和 GDB 调试。

无需安装扩展也可以在终端执行 `make`、`make run`、`make test`。

参考：[VS Code Remote-SSH 官方文档](https://code.visualstudio.com/docs/remote/ssh)。
