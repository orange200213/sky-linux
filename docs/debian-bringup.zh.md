# sky 的 Debian 13 USB 调试环境

适用于 Xiaomi Redmi 12 5G（SM4450 / sky）的 ARM64 镜像。内核用项目已有的
`7.3.0-sky`，Debian 根文件系统用 Trixie `minbase`、systemd 和 OpenSSH。

## 产物

- `out/sky-debian/sky-debian-initramfs.cpio.gz` 是可嵌入内核的救援 initramfs。
- `out/sky-debian/sky-debian-rootfs-arm64.tar.zst` 解压后自带顶层 `skyroot/`。
- `out/sky-debian/sky-debian-boot-v4.img` 是项目 shim 打包好的启动镜像，含内核、DTS 编译出的 DTB 和救援 initramfs。
- `out/sky-debian/sky-debian-lowbank-boot-v4.img` 使用 M1 的低地址内存布局和启动器 framebuffer。此前若停在 `LINUX jumping`，这台手机应使用此镜像。

initramfs 在切根以前绑定 ACM 和 NCM。它按 GPT 标签 `linuxroot` 查找 ext4
分区，从其中的 `skyroot/` 启动 Debian。部署时将根文件系统归档解压到已挂载的
`linuxroot` 顶层，并保留文件所有者和权限。如果那里已有 `skyroot/`，先备份
旧系统目录，再展开新归档。分区与启动槽位的背景见 [安装说明](install-and-usage.md)。

## USB 登录和救援

Debian 启动后，NCM 上提供 `192.168.7.1/24`，DHCP 分配
`192.168.7.10` 到 `192.168.7.50`。如需在电脑端手动配置该网卡，可用
`192.168.7.20/24`。这个 USB 网段不下发默认网关或 DNS。

```powershell
ssh root@192.168.7.1
```

SSH 使用构建时传入的公钥，设备主机密钥在 Debian 首次启动时生成。系统日志
持久化到 `/var/log/journal`，可用 `journalctl -b` 查看。

找不到 `linuxroot`、无法挂载 ext4、根文件系统缺失或切根失败时，用串口终端打开
USB ACM 对应的 COM 端口（Linux 上通常为 `/dev/ttyACM0`），回车进入
`sky-rescue #`。这是物理 USB 上的 root 救援 shell。可运行 `dmesg`、
`cat /proc/partitions`、`mount` 检查启动现场。也可用内核参数 `sky.rescue=1` 主动进入救援。

在 QEMU ARM64 中用 Linux 的 `dummy_hcd` 回环测试了 USB 复合 gadget。NCM
客户端从 DHCP 获得地址后，以公钥登录 Debian 并执行命令，系统日志写入了磁盘。
未提供 `linuxroot` 以及根文件系统的 `/proc` 目录结构不合法时，两种情况均从
ACM 进入了救援 shell。

在 Redmi 12 5G（river_jp，JP 固件 `V816.0.13.0.UMWJPXM`）上，用
`fastboot boot` 临时启动通过。多段内存版在 `setup_arch()` 返回后停止推进。
同一个诊断内核采用 M1 的低地址内存设备树后进入 ACM 救援，串口实测可以只读
挂载 `/dev/sda21`。随后用低地址内存 Debian 镜像切到 `/dev/sda21[/skyroot]`，
通过 NCM 获取 DHCP 地址并完成公钥 SSH 登录。该镜像下 `MemTotal` 约为 1.13 GiB。

当前 Windows 主机能使用 ACM，但为 NCM 报缺驱动（Code 28）。可用
`usbipd list` 找到 `1d6b:0104` 的总线 ID，由管理员执行 `usbipd bind`，
然后用 `usbipd attach --wsl` 将复合设备接入 WSL。WSL 中使用 NCM 网卡获取
DHCP 地址后，可以这样使用 Windows 上现有的 SSH 私钥。 [Microsoft 的 USB 转接说明](https://learn.microsoft.com/en-us/windows/wsl/connect-usb)

```powershell
ssh -o 'ProxyCommand=wsl.exe -d debian-trixie --exec /usr/bin/nc %h %p' root@192.168.7.1
```

## 在 WSL Trixie 重建

构建依赖包括 `mmdebstrap`、`qemu-user`、`qemu-user-binfmt`、`cpio`、`zstd`
和 `gcc-aarch64-linux-gnu`。在当前 WSL 中，从 PowerShell 运行以下命令。

```powershell
wsl -d debian-trixie -- bash /mnt/d/redmi125g/tools/build-sky-debian.sh --authorized-key /mnt/c/Users/orange/.ssh/id_ed25519.pub --boot-image
```

只制作用于启动的文件时，把 `--authorized-key ...` 换成 `--initramfs-only`。
保留 `--boot-image` 会一并重编内核并打包 shim。
加上 `--m1-compatible` 生成低地址内存版。它只向 Linux 描述从 `0x80000000`
开始的 `0x68e00000` 字节，暂时不使用其余内存。

真机启动标记、缓存位置和后续调试基线见 [交接文档](handoff-debian-sky.zh.md)。
