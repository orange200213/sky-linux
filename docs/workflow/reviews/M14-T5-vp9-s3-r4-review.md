# VP9 S3-r4 实机验收通过 · 2026-12-28

0032 修复了系统 FFmpeg 与使用系统库的 mpv 在 #92 上输出 64/44 帧的问题。**S3 的本地 VP9 Profile 0 8-bit 测试矩阵通过。** [验收日志](../../m14-video/logs/20261228-1705-t5-vp9-s3-r4.txt) · [Firefox 结束画面](../../m14-video/logs/20261228-1705-t5-vp9-s3-r4.jpg)

## 复测

SM4450 sky 从 fastboot 临时启动 7.3.0-sky #93。0018–0031 基线增量应用 0032，零 fuzz 试打和镜像构建成功。boot SHA-256 为 `34e49ac765b2ed56a516f93c1ac8146c251b6de3114654ebdfa97164f3be3738`。未刷写 boot 或替换用户态库。沿用 r3 两条 30 fps、2 秒、多层 Alt-Ref + SEF WebM 和相同 NV12 参考。

| 解码路径 | 1280×720 | 1920×1080 |
|---|---|---|
| Debian FFmpeg vp9_v4l2m2m，开关跟踪各一次 | 两次 60/60 | 两次 60/60 |
| 系统 mpv --no-config --hwdec=v4l2m2m-copy | 60/60 | 60/60 |
| 私有 rpi-FFmpeg vp9_v4l2m2m | 60/60 | 60/60 |
| 直接 V4L2 三轮、冷唤醒和热复用 | 180/180 | 180/180 |
| Firefox 正式入口、独立配置 | 60 帧，0 丢帧 | 60 帧，0 丢帧 |

系统 FFmpeg 与 mpv 通过 ldd 确认使用 Debian libavcodec.so.61，显式选择硬解。所有命令行 NV12 导出均经 cmp 和 m14-nv12-compare.py 验证，无偏移、空白、重复或截断。六份 FFmpeg framehash 的 PTS 依次为 0–59。Firefox RDD 持有 /dev/video1，使用 vp9_v4l2m2m 和 DRM PRIME，两个页面都到达 ended。H.264 multiframe 24×3、FFmpeg 和 GStreamer 360p/720p 通过。

## 驱动与边界

0032 在 Gen2 VP9 活跃会话内将无数据、无偏移、无控制标志且未损坏的 RAW 缓冲重新送回固件。跟踪可见 T2r5 REQUEUE，日志受 rx_count 限制，不能推断总数。两份 strace 均有 LAST、无 BUF_FLAG_ERROR，私有库未触发空缓冲兜底。无 session error、SYS_ERROR、WD_TIMEOUT 或重排队告警。结束时 trace_probe=N，测试浏览器已退出。

Operator 修正了工具对空参考和合法纯色帧的判定，验证空文件、相同零帧、相同纯色帧和异常零帧四例。旧内核沿用 r3 实测，未重新采集 #92 原始空帧。未测连续 32 次异常回落、故障注入、长时间播放或动态分辨率切换。mpv 自动选择策略未测。

设备记录在 /root/m14-s3r1/r4/，本地原始日志、镜像和脚本在 backup/m14/20261228-vp9-s3-r4/。完整 rootfs 镜像仍需纳入 r3 私有库，部署旧镜像会覆盖手机上已验证的 Firefox 修复。
