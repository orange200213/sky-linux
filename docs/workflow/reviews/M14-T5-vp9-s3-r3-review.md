# VP9 S3-r3 · Firefox 本地 WebM 硬解通过

2026-12-28，sky #92（0031），[设备记录](../../m14-video/logs/20261228-1303-t5-vp9-s3-r3.txt) 和 [结束画面](../../m14-video/logs/20261228-1303-t5-vp9-s3-r3.jpg)。素材为两条 2 秒、30 fps、60 帧的 VP9 Profile 0 8-bit SEF WebM。未测在线长视频、动态切换分辨率或 10-bit。

## 逐项对照

1. 原 rpi 库两个尺寸均在 DQEVENT 返回 ENOENT 后退出 69，输出 0 帧。Gemini 的 venus-vp9-empty-cap 补丁仅对 qcom-venus VP9 的 ERROR 空 CAPTURE 且非 LAST 重排队，连续上限 32。两组各重排队 26 次，均正常 drain 至 EOF，紧凑 NV12 与软件参考 cmp 一致。
2. 仅这一修复时，Firefox 720p 循环有 302 次输出但缺 PTS 0，只有 59 个不同时间戳。1080p 首包 68,353 B，首次 PSC 为 1920×1088，输出 26 帧后再报 1920×1080，触发 DRC unsupported、-34、RDD -5。
3. Operator 增加独立 venus-vp9-packet 补丁。在上述专用 quirk 下直接排入原始 VP9 包，跳过 FFmpeg 添加的 extradata。未按固定长度裁剪输入，也未放宽驱动 DRC 检查。首包回到 35,416 / 68,341 B，首次 PSC 即为 1280×720 / 1920×1080。循环各 302 次输出，均覆盖 60 个时间戳。两条 CLI 再次 cmp 通过。H.264 720p 60 帧 SHA-256 与 r2 相同。
4. 手机已备份并替换 /opt/ffmpeg-venus/lib/libavcodec.so.61.19.101。通过 /usr/bin/firefox-esr、独立配置、关闭循环再测两轮。两尺寸均由 RDD 使用 vp9_v4l2m2m、DRM PRIME 和 /dev/video1。每轮各 60 个唯一 PTS，起点 0，终点 1,967,000 µs。页面均 ended、2.00/2.00 s、frames=60、dropped=0，结束画面正常。最后一轮 trace_probe=N。

循环阶段 RDD 进程的五次采样，硬解 720p/1080p 消耗 21/19 CPU ticks，关闭硬解后分别为 227/445 ticks（100 Hz，约 4 秒，含采样开销）。硬解末次 RSS 69,764/82,868 KiB。该对照只代表 RDD，未测整机功耗。

## 集成与遗留

tools/build-rpi-ffmpeg.sh 依次严格应用 sky-dims、venus-vp9-empty-cap、venus-vp9-packet。干净基线逐个零 fuzz 干跑及实际应用后，四份源码与实测构建树逐字节相同。已更新 out/rpi-ffmpeg/ffmpeg-venus-arm64.tar.gz，未重建完整 rootfs 镜像。新库 SHA-256 为 3e8bb579c8ad031e570eb0d63ec449e0908ad22a14c00ac0bd6068c2dd3832a7。旧库在手机 /root/m14-s3r1/r3/before.so，原包、日志及截图在 backup/m14/20261228-vp9-s3-r3/。部分循环会话的 dmesg 起始标记被覆盖，正式入口实测改用实时采集。

使用 LD_LIBRARY_PATH=/opt/ffmpeg-venus/lib 的 mpv v4l2m2m-copy 两条 rawvideo NV12 输出均 cmp 通过。默认系统库下，mpv 导出 88,473,600 / 136,857,600 B，分别对应 64/44 帧，首字节不符。系统 FFmpeg 即使使用 -fps_mode passthrough 也报告 64/44 帧。该路径仍待修复，未替换 Debian 系统库。
