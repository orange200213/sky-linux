# M14-T5（VP9 阶段 3）验收报告：⚠️ 未通过，720p/1080p VP9 HFI START 报错

日期：2026-12-28。Gemini 交付代码审查与本地 Firefox 测试页；Operator 完成设备验收。

交付：新增 `tools/m14-vp9-firefox-test.html`。Gemini 未改动 0028/0029、`m14-venus-vp9.c`、rootfs 或 Firefox wrapper，也未声称实机通过。静态测试页检查通过；页面仅读取白名单内本地 `.webm` 文件，无外网请求，并显示分辨率、播放时间和帧计数 HUD。

## 结论

S3 **未通过**。720p 和 1080p VP9 直接 V4L2 测试在收到 `SOURCE_CHANGE` 前由固件返回 session error；rpi-ffmpeg 和系统 FFmpeg 均 0 帧失败，mpv 尝试 V4L2 硬解后回退软件。Firefox RDD 确实尝试 `vp9_v4l2m2m` / DRM_PRIME，但随后走 VP9 软件解码，没有 `/dev/video1` 持有者。本轮不能认定 Firefox VP9 硬解可用。

详细命令和日志见 [`20261228-1155-t5-vp9-s3-operator-verify.txt`](../../m14-video/logs/20261228-1155-t5-vp9-s3-operator-verify.txt)。

## 验收结果

- **素材有效**：两条 60 帧、Profile 0、含真实 SEF 的 IVF 均通过 `--inspect-only --require-sef`。软件 reference 完整生成，排除了素材头或 reference 生成失败。
- **直接 VP9 硬解**：1280×720 与 1920×1080 均 `FAIL stage=no POLLPRI for SOURCE_CHANGE`。trace 中两个会话都依次到达 `T2r5 OPEN` 和 `SCRATCH_VP9`，然后收到 `type=0x1000005 flags=0x4 port=1` HFI 错误及 `session error 1001`。1080p 请求实际按 coded 1920×1088 打开，scratch 为 `bin=12533760 line=389888`。
- **FFmpeg / mpv**：rpi-ffmpeg CLI 显式设置 `LD_LIBRARY_PATH=/opt/ffmpeg-venus/lib` 并确认加载正确动态库；720p/1080p 均在 V4L2 OUTPUT 上收到 `POLLERR` / `EIO`，0 帧，exit 69。系统 FFmpeg 720p 也是 0 帧。mpv 进程 exit 0，但日志清楚显示硬解失败后 `Using software decoding`，不计硬解通过。
- **Firefox**：720p/1080p 日志都出现 `Initialising V4L2-DRM FFmpeg decoder`、`vp9_v4l2m2m`、`Requesting pixel format DRM PRIME`；随后 RDD 使用软件 VP9。两个 dmesg 会话都有同一 HFI start 错误；采样时没有进程持有 `/dev/video1`。截图没有捕到 Firefox 窗口，因此没有把画面外观列为已验收。
- **回归**：失败会话后 640×360 VP9 SEF 60/60 单 pass 恢复通过。H.264 multiframe 24×3、FFmpeg 和 GStreamer 640×360/1280×720 全 PASS。
- 收尾时 `trace_probe=N`，未发现 SYS_ERROR、WD_TIMEOUT、panic 或 hung task。没有重编内核、重启设备或改动 0028/0029。

## 后续

需要 bridge 把本报告和日志交回 Gemini，基于 HFI start 错误定位阶段 3 高分辨率阻断。若最终确认是内核问题，再提交只包含 VP9 Gen2 必要改动的 0030 增量补丁，并重新做 Werror 构建及 Operator 设备验收。当前 S3 交付不能标记为通过。
