# VP9 S3-r2 · 2026-12-28

**0031 通过，S3 应用层仍阻塞。** [设备日志摘录](../../m14-video/logs/20261228-1238-t5-vp9-s3-r2.txt) · [下一轮任务](../briefs/M14-T5-vp9-s3-r3.md)

增量构建后由 #91 执行 reboot -f，Android ADB reboot bootloader，fastboot boot 临时启动 #92。boot SHA-256 为 `bf5e6fd21a313f86843c4e089e3ece018bf9722eb17498e4513b63cad689eca9`。原始记录和截图备份于 backup/m14/20261228-vp9-s3-r2/，设备工作目录 /root/m14-s3r1/。

## 直接硬解

同一批 60 帧 SEF 素材，唯一内核变化为 0031。720p、1080p BIN 分别为 7,188,480 和 16,293,888 B，均满足固件需求。START 资源错误消失。延迟 200 ms 的 720p 也通过。两个尺寸各三轮 SHA-256 180/180、PTS 单调。1080p NV12 为 1920×1088，stride 1920、scanlines 1088，visible 1920×1080。640×360 前后各 60/60，trace 关闭后 0 条 T2r/FWDBG。

## 应用层

- 系统 FFmpeg vp9_v4l2m2m 使用 /dev/video1，720p/1080p 分别报告 64/44 帧，两者输出均与参考首字节不符。mpv 两者均显示 v4l2m2m-copy 硬解并到达 EOF，null 输出无法证明画质或完整帧数。
- /opt/ffmpeg-venus/lib 下的 rpi-FFmpeg 两者均 0 帧、exit 69。720p SEF 和另制普通 I+P 的 strace 均显示首次 DQEVENT 成功，随后 CAPTURE DQBUF 带 ERROR、无 LAST，再次 DQEVENT 返回 ENOENT。多平面实际空载荷取证来自 HFI DONE used=0。直接工具同样遇到空返回，跳过后仍正常出帧。
- Firefox 独立配置测试，v4l2test 含 VP90，profile 0。两个尺寸均请求 DRM PRIME、初始化成功、内核到达 PSC，随后 avcodec_send_packet 返回 -2，RDD 转用软件 VP9。硬件输出日志 0 帧。截图可见测试图，未采到持续持有设备的 RDD，CPU 与软解对照无有效硬解样本。
- H.264 multiframe 24×3、系统 FFmpeg/GStreamer 两尺寸通过。rpi-FFmpeg H.264 720p 60 帧紧凑 NV12 与软件 SHA-256 均为 fec0a9d7c70a7779c39d2d3d64c35c39afd05e453ad9d4778427dc8df0c23e50。初次拿带 padding 的 GStreamer 文件比较产生差异，已改用相同布局复核。mpv H.264 报硬解。结束时 trace_probe=N，Firefox 已退出。
