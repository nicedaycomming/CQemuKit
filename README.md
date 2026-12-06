# CQemuKit v1.82

仓库地址：<https://github.com/whoishow/CQemuKit>

面向 Linux 与移动端终端的 QEMU 虚拟机管理器，用 C 与 ncursesw 写成，单文件运行、不依赖图形界面，也不需要 Python 或 PIL：截图走 QEMU 的 `screendump`，PNG 由内置 C 代码直接编码（`tools/dev/` 下两个预览脚本是开发期用的，不属于程序运行链路）

功能覆盖虚拟机的创建、配置、启动与控制：硬件与固件选择、磁盘与光盘、共享文件夹（9p + FAT 双挂）、VNC 与 SSH 端口、QEMU 监视器、串口控制台、PNG 截图、运行日志与启动命令查看，以及启动前的 QEMU 与固件环境自检

本工程是原单文件 `vmqemu.c`（5813 行）按《cqemukit-Linux通用化-设计定稿》第 14 节拆成一包源码的成果。

## 依赖与 ncursesw

界面用 ncurses 的宽字符版本（`ncursesw`，w = wide），链接参数是 `-lncursesw`

普通版 ncurses 按字节计算宽度，一个汉字占 3 字节却只占 2 列，中文界面会错位、串行；宽字符版用 `wcwidth` 取每个字符的实际列宽，全角汉字、框线符号都能对齐

Debian/Ubuntu 装 `libncurses-dev`（提供 `libncursesw.so`），Fedora 系装 `ncurses-devel`，Arch 装 `ncurses`；运行期只需要 `libncursesw.so.6`

## 目录

```
cqemukit/
├── Makefile
├── README.md
├── cqemukit              # 编译产物（make 之后才有）
├── orig_vmqemu.c         # 改造前单文件原样备份，供 argv 回归比对
├── src/
│   ├── cqemukit.h        # 唯一公共头：类型、宏、全部模块原型
│   ├── app.c             # 
## 平台覆盖

代码只用 POSIX + ncursesw，不依赖任何 GNU 扩展（无 `asprintf` / `getline` / `popen` / `strdupa` / `wordexp`），`-std=c99 -Wall -Wextra` 零告警。只考虑 64 位目标。

实测结果（2026-12）：

- glibc x86_64：gcc 编译、76 项单测全过、界面正常。
- musl x86_64：用 `x86_64-linux-musl-gcc` + 交叉编出来的 ncursesw 静态构建，`--version` 可运行、`make check` 76 项全过。
- musl aarch64：`aarch64-linux-musl-gcc` 静态构建通过、零告警（本机没有 ARM 机器，未做运行验证）
- Termux（Android bionic，aarch64）：实机 `make` 通过并运行。

设计上处理过的差异：`PATH` 不全时补 `$PREFIX/bin`、`/usr/local/bin`、`/usr/bin`；AF_UNIX 路径超长或 `/sdcard` 是 FUSE 挂载时退回 `TMPDIR`；稀疏盘；无 root；终端非 UTF-8 时线框退成 ASCII（`ui_init` 里先 `setlocale`，否则宽度全算错）；终端窄于 74 列或矮于 18 行退回整屏卡片版。

没覆盖的：32 位目标（明确不支持）；aarch64 只在编译层验证过，运行需要真机或 ARM 主机。

## 环境检查与自动修复

环境检查页按主页那套排版：`宿主` / `虚拟机监控程序` / `固件` / `检查结果` 四段，段标题带细线，左边浅灰标签，右边值，最右一列状态（正常绿、缺失红、可选灰）。

缺东西时底行直接问 `是否修复以上问题 [d` 输出逐字节一致（固件路径归一后）。
- `tools/dev/`：两个开发期预览脚本（`ui_snap.py` 转文本、`ui_png.py` 渲染 PNG）。程序本体不调用它们，只是调试界面时省得手敲；运行时依赖为零，删掉整个 `tools/` 目录照样编译运行。

## 尚未做（设计文档明确排除）

依赖注入式重构、qemu-user、VFIO/vhost/vDPA/storage-daemon/pr-helper/QMP 面板等 L4 功能，以及原文档里 L1+L2 的功能扩展，均不在这一期。test pair badge
