# M14-T4（VP9 设计）验收（Operator）：✅ 设计通过 —— `VP9-DESIGN.md` 依据充分、方案可执行；进入阶段 1（补丁 0028）

日期：2026-12-28 09:3x。交付：`docs/m14-video/VP9-DESIGN.md`（42 KB，读码/设计，只读；未改驱动/未碰设备）。

## 结论：✅ 通过（设计质量好，无阻塞问题）
- 事实核查到位：固件 `venus.mbn` 有完整 VP9 解码器（`vpx_decoder.c`/`vfw_vpx_*`/`vp9Dec_*` 125 处；**无** HEVC 那种
  `not supported in this core` fuse 字符串）；`hfi_platform_v4.c caps_lite[2]` 已预置 VP9 DEC（128..1920、8160 MB = 1080p 上限）；
  仅 Profile 0 8-bit（固件字符串拒绝 4:2:2/4:4:4/RGB/10-bit）。
- 协议映射正确且给出依据：`PROP_CODEC(0x03000100)` ← `HFI_VIDEO_CODEC_VP9(0x4000)` → Gen2 枚举 `5`；新增
  `PROP_BIT_DEPTH(0x0300010f)`（`0x00080008`）；`change_vp9[]` 6 项（RESOLUTION/CROP/BIT_DEPTH/MIN_COUNT/PROFILE/LEVEL）；
  不发 `PROP_CODED/PROP_POC/PROP_TIER/PROP_SIGNAL`、不发 `PROP_OPB_ENABLE/PROP_COMV_BUFFER_COUNT`（0 命中）。
- 关键发现（节省大量内存/时间）：**VP9 不分配/不入队 `BUF_COMV`/`BUF_NON_COMV`**（COMV 内嵌在 `BUF_PERSIST=9,268,992 B`），
  只需 `PERSIST + BIN + LINE`（≤720p ~14.5 MiB、1080p ~21.2 MiB，比 HEVC 省 60%）；固件自己做 header/superframe 解析
  （host 原样透传 raw frame / superframe）；无 B 帧重排（PTS 单调）；alt-ref / `show_existing_frame` 固件内建；DPB 初值 9、可升至 11。
- 改动面小：`vdec.c`（`vdec_supported()` 放行 `V4L2_PIX_FMT_VP9`、`vdec_s_fmt()` 同步 `hfi_codec`）、
  `vdec_ctrls.c`（Gen2 下 VP9_PROFILE 仅 `PROFILE_0`，让 rpi-ffmpeg `check_profile()` 遇 10-bit Profile 2 优雅回退软解）、
  `hfi_gen2_dec.c`（open/start_input/scratch_vp9/subscribe/decode_reply/settings_change 参数化）。
- 分阶段计划清晰（0028 单帧 → 0029 多帧/alt-ref/superframe/640×360/Profile2 拒绝 → 0030 或免改核 720p/1080p + Firefox），
  每阶段有 PASS 行格式、素材生成（libvpx-vp9）与逐帧 SHA-256 校验法、风险与 E1–E4 上机实验清单。

## Operator 已跑 E0 基线（2026-12-28 09:3x，设备在 0027 内核 + T4-rpi rootfs）
| 项 | 结果 |
|---|---|
| 系统 ffmpeg 编码器 | `libvpx-vp9` ✓（另有 `vp9_vaapi`，无驱动） |
| `/opt/ffmpeg-venus`（rpi-ffmpeg） | 解码器 `vp9`（软）+ **`vp9_v4l2m2m`** ✓；无 vp9 编码器（正常） |
| GStreamer | `vp9parse` ✓、`vp9dec`（软）✓；**`v4l2vp9dec` 不存在**（trixie 1.26.2 无此插件） |
| `v4l2test -d /dev/video1` | `V4L2_OUTPUT_FMTS: H264`、`V4L2_SUPPORTED TRUE`（基线，符合预期） |
| `v4l2-ctl /dev/video1 --list-formats-out` | 仅 `H264` |

→ **修正/提示（写入阶段 1 brief）**：
1. 阶段 3 的 GStreamer `v4l2vp9dec` 项在 trixie 不存在 → 改为「可选/跳过」，主验收用 stock `ffmpeg vp9_v4l2m2m`、rpi-ffmpeg、mpv、Firefox。
2. 设计里行号（如 `vdec.c:428`、`hfi_gen2_dec.c:xxx`）基于当前树，补丁落地时以实际文件为准（允许行号漂移）。
3. `vdec_ctrls.c` 收紧只对 `core->res->hfi_gen2` 生效，别动 legacy HFI 1xx/4xx 与 H.264 的控件。
4. Firefox 测试用已烘焙的 `/usr/bin/firefox-esr`（包装脚本）即可；`v4l2test` 出现 `VP90` 后 `UseVP9HwDecode` 自动生效。

## 下一步
`docs/workflow/briefs/M14-T5-vp9-s1.md`（阶段 1 = 补丁 0028 + 新测试工具 `tools/m14-venus-vp9.c`），交 Gemini 实现；
Operator 验收：构建 → 上机（`v4l2-ctl`/`v4l2test` 见 VP90；用 libvpx-vp9 生成 320×256 单帧 IVF + 参考 NV12；跑工具得
`PASS codec=vp9 res=320x256 frames=1/1 pass=1/1 sha256_match=1/1`；trace_probe=1 抓 dmesg 看 OPEN VP9 / SCRATCH_VP9 / PSC prof=0
bd=0x80008 min=9|11；H.264 回归：`venus-multiframe` 3-pass + `m14-play-h264.sh test` + Firefox H.264）。
