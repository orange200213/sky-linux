# Debian arm64 rootfs · Firefox VP9 集成记录

2026-12-28 在 README 提交 `952bedc` 后重建。复用 Debian trixie 基础包缓存，从头组装完整 skyroot。保留 [S3-r4 已验收](M14-T5-vp9-s3-r4-review.md) 的 #93 boot。新归档已解包验证，本轮未重新部署到手机。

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
