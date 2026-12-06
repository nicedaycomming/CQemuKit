# CQemuKit v1.82

仓库地址：<https://github.com/whoishow/CQemuKit>

面向 Linux 与移动端终端的 QEMU 虚拟机管理器，用 C 与 ncursesw 写成，单文件运行、不依赖图形界面，也不需要 Python 或 PIL：截图走 QEMU 的 `screendump`，PNG 由内置 C 代码直接编码（`tools/dev/` 下两个预览脚本是开发期用的，不属于程序运行链路）

功能覆盖虚拟机的创建、配置、启动与控制：硬件与固件选择、磁盘与光盘、共享文件夹（9p + FAT 双挂）、VNC 与 SSH 端口、QEMU 监视器、串口控制台、PNG 截图、运行日志与启动命令查看，以及启动前的 QEMU 与固件环境自检

本工程是原单文件 `vmqemu.c`（5813 行）按《cqemukit-Linux通用化-设计定稿》第 14 节拆成一包源码的成果。

## 依赖与 ncursesw

界面用 ncurses 的宽字符版本（`ncursesw`，w = wide），链接参数是 `-lncursesw`

普通版 ncurses 按字节计算宽度，一个汉字占 3 字节却只占 2 列，中文界面会错位、串行；宽字符版用 `wcwidth` 取每个字符的实际列宽，全角汉字、框线符号都能
- `tools/dev/`：两个开发期预览脚本（`ui_snap.py` 转文本、`ui_png.py` 渲染 PNG）。程序本体不调用它们，只是调试界面时省得手敲；运行时依赖为零，删掉整个 `tools/` 目录照样编译运行。

## 尚未做（设计文档明确排除）

依赖注入式重构、qemu-user、VFIO/vhost/vDPA/storage-daemon/pr-helper/QMP 面板等 L4 功能，以及原文档里 L1+L2 的功能扩展，均不在这一期。test pair badge
