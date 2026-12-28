# VP9 S3-r1 实机验收 · 2026-12-28

**0030 诊断通过，S3 仍阻塞。** [设备日志](../../m14-video/logs/20261228-1222-t5-vp9-s3-r1.txt) 按 base、hd、delay、full、quiet、h264 排列，含 FWDBG 与错误包。三种 SEF 流均为 60 帧，分别执行一次。直接解码尚未恢复，本轮未重复浏览器测试。

| 可见尺寸 | coded | BIN 下发 B | 固件 HDR + RESIDUE B | 余量 B |
|---|---|---:|---:|---:|
| 640×360 | 640×368 | 5,652,480 | 1,258,496 + 4,194,304 | +199,680 |
| 1280×720 | 1280×720 | 5,652,480 | 1,658,880 + 5,529,600 | −1,536,000 |
| 1920×1080 | 1920×1088 | 12,533,760 | 3,760,128 + 12,533,760 | −3,760,128 |

固件 BIN 总量分别为 0x533400、0x6db000、0xf8a000。另报 MACRO scratch 0x5800、0xac00、0xfd00 和 persist 0x8a1d00，均低于对应驱动分配。三个失败会话的 START 同消息第二包为 0x04000005（本地 Linux iris_hfi_gen2_defines.h 定义为 HFI_ERROR_INSUFFICIENT_RESOURCES），两包均无载荷。BIN 缺口已证实，是否足以解释全部故障需单变量复测。

720p 延迟 200 ms 时 START 于 39.584034 s 发出，39.586024 s 报错，无首帧 HFI QBUF。用户态 poll 超时返回 0，随后 VIDIOC_QBUF 报 EIO。该 START 故障不依赖首包内容。常规 720p、1080p 均无 SOURCE_CHANGE。启动日志未见 suppressed。0030 的 64 条额度位于 core，每次 open 重置，本轮仅验串行会话。

640×360 前后各 60/60 SHA 匹配，关闭 trace 后 0 条 T2r/FWDBG。H.264 multiframe 24×3、FFmpeg 和 GStreamer 360p/720p 通过。trace_probe=N。

增量构建成功，ADB → fastboot boot 临时启动 #91。boot SHA-256 为 `135567ae2703ada04f54c92895e6552cb5f23ce019e746da0bc93d8609b09476`。工具 SHA-256 为 `ffe23e7bbc43dc06caaf2cd87a3ca6c366d9fc7e8bef70ab7817f127ed440406`。设备目录 `/root/m14-s3r1`，本地备份 `backup/m14/20261228-vp9-s3-r1/`。
