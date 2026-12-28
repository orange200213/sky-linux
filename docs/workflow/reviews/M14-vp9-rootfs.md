# Debian arm64 rootfs · Firefox VP9 集成记录

2026-12-28 在 README 提交 `952bedc` 后重建。复用 Debian trixie 基础包缓存，从头组装完整 skyroot。保留 [S3-r4 已验收](M14-T5-vp9-s3-r4-review.md) 的 #93 boot。新归档已在手机部署并完成首次启动验收。

| 本地文件 | SHA-256 |
|---|---|
| out/sky-debian/sky-debian-rootfs-arm64.tar.zst（709,130,444 B） | `0e30ea8a9262da8e40fa8e4c4d24c093d5c9aa7cc98981a653481874ea5c9913` |
| out/sky-debian/sky-debian-boot-v4.img | `34e49ac765b2ed56a516f93c1ac8146c251b6de3114654ebdfa97164f3be3738` |
| out/rpi-ffmpeg/ffmpeg-venus-arm64.tar.gz | `f393f5f4a0fd6af12918f3fc5799f7ecac0805db1a0c05dc006441e7a9968892` |

## 构建与验证

用已在手机验证的 rpi-FFmpeg 包和 Mesa 26.3.3 运行 `bash tools/build-sky-debian.sh --authorized-key /path/to/id_ed25519.pub`。重建的 initramfs 与 #93 原件一致。新归档包含 [S3-r3 两项修复](M14-T5-vp9-s3-r3-review.md)，分别处理非 LAST 空 CAPTURE 和 VP9 首包 extradata。

- 解包后，私有 `/opt/ffmpeg-venus/lib/libavcodec.so.61` 与手机 SHA-256 均为 `3e8bb579c8ad031e570eb0d63ec449e0908ad22a14c00ac0bd6068c2dd3832a7`。
- 桌面入口为 `Exec=/usr/bin/firefox-esr %u`。启动脚本与手机哈希一致，优先加载私有库。系统库独立保留。
- 在解包目录 chroot 中运行 ARM64 系统及私有 FFmpeg，两者均列出 h264_v4l2m2m 和 vp9_v4l2m2m。检查了 Venus 固件、Mesa GBM、Firefox、mpv 和 SSH 公钥。硬件播放证据见 S3-r4。

## 本地备份

- 构建前 `backup/m14/20261228-1708-vp9-pre-rootfs/` 含 main 至 d14d79d 的完整 Git bundle、旧 rootfs、#93 镜像与内核产物、Mesa 和 FFmpeg 包。旧 rootfs 缺少 VP9 修复。
- 构建后 `backup/m14/20261228-1712-vp9-rootfs/` 含新 rootfs、配套 boot、构建日志和验证脚本。两个目录均含 SHA256SUMS。二进制归档留在本地。

## 实机首次启动

在同一 ext4 分区的独立目录解包，按归档逐项核对 42,966 个条目，普通文件 SHA-256、链接、属主和模式无差异。#93 未启用 EXT4_FS_POSIX_ACL 和 EXT4_FS_SECURITY，无法完整恢复 journal 目录的 POSIX ACL 和 gst-ptp-helper 的文件能力。journald 正常，PTP 未测。迁移 Wi-Fi 和 SSH 配置后，使用 renameat2(RENAME_EXCHANGE) 切换目录，保留旧树。重启路径为 Debian reboot -f → Android → adb reboot bootloader → fastboot boot。

- 原树 inode 3325953，现位于 linuxroot 分区顶层的 `skyroot.old-20261228-pre-vp9`。新树 inode 3514370，启动后根目录 inode 相同。旧用户数据和浏览器配置仍在旧树。回滚时从独立维护环境挂载该分区，保留新树并将旧树改回 `skyroot`。
- 内核日志在 1.684 秒交接 /dev/sda21:/skyroot。systemd 报告 24.503 秒启动完成，graphical.target 在用户空间第 22.783 秒达到，0 个失败单元。Wi-Fi 自动连接，原 SSH 主机密钥严格验证通过。重启后逐文件比较 NetworkManager 连接、/etc/ssh、root 授权文件和 SSH socket 配置均一致。
- Xfce、FD613 加速、蓝牙上电、Novatek 输入设备、3.2 GiB zram、NTP 均正常。启动日志有 SoundWire 校验、PMIC 和缺失 locale 文件提示。PipeWire 默认 Speaker，GStreamer 静音播放通过，未主观检查扬声器、触控或蓝牙音频。
- VP9 720p/1080p 直接解码各 180/180，系统 FFmpeg、mpv v4l2m2m-copy、私有 FFmpeg 各 60/60，H.264 回归通过。Firefox 两轮各输出 60 帧。开跟踪首轮 720p 页面报告掉 1 帧，1080p 为 0。关跟踪复测两条均 ended、60 帧、掉帧 0。记录在 backup/m14/20261228-vp9-rootfs-firstboot/。

## 启动布局和发布建议

[initramfs 的 init](../../../initramfs/debian/init) 最多扫描约 20 秒，在 /sys/class/block/*/uevent 查找 GPT 分区名 `PARTNAME=linuxroot`。以 ext4 挂到 /mnt，要求 /mnt/skyroot 不是符号链接且含 etc/sky-debian。在 chroot 中检查 systemd，然后绑定挂载该目录，由 [sky-switch-root](../../../initramfs/debian/switch-root.c) 移入 /proc、/sys、/dev、/run，切换根并执行 systemd。缺分区、目录或预检失败会进入救援流程。本机 linuxroot 是 sda21，Android userdata 是 sda20。分区号不能作为其他机器的安装依据。

建议发行配套 boot、脱敏的 rootfs.tar.zst、校验清单和安装工具。归档已经带 skyroot/ 顶层，安装工具可在有权限的 Linux 或恢复环境校验唯一的 linuxroot 分区与空间，解到同分区临时目录，保留属主和权限，写入用户自己的 SSH 公钥，再预检和切换。升级保留旧树及设备专属配置。首次安装需要事先准备分区，单纯 fastboot boot 不会创建分区或解压文件。当前个人构建含构建者的 root 授权公钥，公开版须移除该授权并处理默认密码和自动登录。不要从运行中的系统复制私有配置或主机密钥到发行包。

整分区镜像只适合预先约定分区布局的首次初始化。整分区写入会覆盖已有文件与原地备份，镜像内部仍需包含 skyroot/，目标 GPT 分区仍须叫 linuxroot。禁止根据本机 sda 编号覆盖其他设备的分区。
