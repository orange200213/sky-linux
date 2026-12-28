# M14-T4（接手：Gemini，读码/设计任务）— VP9（Profile 0，8-bit）硬件解码设计（只读代码 + 写设计）

> **自包含任务包**。角色：**你=读代码/固件字符串/参考实现，产出 VP9 8-bit 解码的设计文档与实施方案**；
> **Operator=之后按方案实现/上机**。本轮**只做设计与读码**（可写文档/小分析脚本，不改内核驱动、不碰设备、不 commit）。
> 背景：HEVC 8-bit 设计（`docs/m14-video/HEVC8-DESIGN.md`，已交付）先**留档暂缓**；经评估对「Firefox 网页硬解」目标
> **VP9 应用面 > HEVC**（YouTube/WebM/WebRTC 走 VP9/AV1，AV1 固件不支持；Linux Firefox/Chrome 网页几乎不用 HEVC），
> 故转向 **VP9**。范围：**仅 VP9 Profile 0（8-bit 4:2:0）解码**；不做 AV1、不做 HEVC（设计已留档）、不做 10-bit、不做编码。

## 0. 已确认事实（Operator 查过，直接用）
- 设备 Redmi 12 5G「sky」SM4450，AR50-Lite，固件 `firmware/qcom/venus-7.0/venus.mbn`（`video-firmware.2.6-466e8c…`），HFI Gen2。
- probe：`codecs=5`、`dec=0x6002`（3 个解码条目：H.264 / HEVC / **VP9**）、`enc=0x2002`；固件字符串有完整 VP9 解码器
  （`vfw_vpx_*`、`vp9Dec_Start/QBuf/Resume_c2/SendIPSC/SendOPSC/SetIntProperty_c2/PopulateDPBList`、`dx_vpxDecVP9DecodeFrameTag`、
  `VenusParseVP9FrmHdr`、`vfw_vpx_parse_hdr.c`、`CMD_VP9_PARSE_HEADER`、`CMD_VP9_SUPERFRAME_PARSING`、
  `pDec->sizeOfSubFramesInSuperFrame[%d]`、`VP9 SuperFrame - ...`、`HFI_PROP_CODED_FRAMES: no interlace support for VP9`、
  `HostDriver: vpxDec_SessionSetProperty - Picture Type I required in HFI_PROPERTY_PARAM_VDEC_PICTURE_TYPE_DECODE`、
  `Need bigger yuv buffer pool but cannot destroy pool since we hold required refs (vp9d)`、`VP9D: Key/Intra_only frame or Error resilient mode` 等）。
  固件内部自己做 VP9 header/superframe 解析（`VenusParseVP9FrmHdr` / superframe index chunk）。
- 主线 **iris Gen2**（树内 `drivers/media/platform/qcom/iris/`）有 VP9 参考实现：`iris_hfi_gen2_defines.h`
  `HFI_CODEC_DECODE_VP9 = 5`；`iris_platform_vpu3x.c` `[IRIS_FMT_VP9] = V4L2_PIX_FMT_VP9`；
  `iris_hfi_gen2_command.c`（VP9 profile/level 取 `fw_caps[PROFILE_VP9/LEVEL_VP9]`、`dec_input_config_params_vp9`、
  `dec_output_prop_vp9`、`change_param` 等；L408/440/704/762/928/1080 附近）；
  `iris_ctrls.c` `V4L2_CID_MPEG_VIDEO_VP9_PROFILE/LEVEL`；`iris_platform_common.h` 的 VP9 平台数据成员。
- 我们的 H.264 Gen2 实现（已稳定）：`kernel/patches-build/extra/0018..0027`，重点 `hfi_gen2_dec.c/h`（`venus_gen2_dec_open/start/
  close/settings_change/buffer_done/decode_reply`）、`hfi_gen2.c/h`、`vdec.c`（`vdec_supported()` 现仅放行 H264+NV12；
  `vdec_inst_init` 的 `fmt_out/hfi_codec`；`vdec_gen2_start/release`）。
- 用户态（已烘焙 rootfs，T3/T4）：Debian `ffmpeg 7.1.6`（有 `vp9` 软解 + **`libvpx-vp9` 编码器/解码器** + `vp9_v4l2m2m` 解码器）、
  GStreamer 1.26（`vp9parse`、`vp9dec` 在；`v4l2vp9dec` 待你确认 `gst-inspect-1.0 v4l2vp9dec`）、mpv；
  **`/opt/ffmpeg-venus` = rpi-ffmpeg 7.1.6**（含 `vp9_v4l2m2m`，V4L2-M2M + DRM_PRIME；Firefox 现用它硬解 H.264），
  `/usr/bin/firefox-esr` 包装脚本设 `LD_LIBRARY_PATH=/opt/ffmpeg-venus/lib`。
- Firefox V4L2 硬件解码机制（已实测 H.264 成功）：`GfxInfo::V4L2ProbeDevice()` 用 `/usr/lib/firefox-esr/v4l2test -d /dev/videoN`
  枚举 `V4L2_OUTPUT_FMTS`，看到 `VP90` 会 `mIsV4L2Supported=true; mV4L2SupportedCodecs |= CODEC_HW_DEC_VP9`（→ `UseVP9HwDecode`）；
  解码走 `FindVideoHardwareAVCodec(VP9)` → `vp9_v4l2m2m` + `ChooseV4L2PixelFormat` 选 `AV_PIX_FMT_DRM_PRIME`。
  当前 `v4l2test -d /dev/video1` 输出 `V4L2_OUTPUT_FMTS: H264`（因为驱动 `vdec_supported()` 只放行 H264）——加 VP9 后应变成 `H264 VP90`（格式顺序/pixfmt 名以 v4l2test 为准）。
- 现有限制（沿用 T4-rpi-ffmpeg 结论）：Gen2 驱动 `scratch()`/DPB 按**初始 OUTPUT S_FMT 提示**分配，`settings_change()` 拒绝
  `PSC coded 尺寸 > ALIGN16(初始 out_width/out_height)`（`venus gen2 PSC out of range` → -ERANGE）；rpi-ffmpeg 已打补丁传 avctx 宽高，
  Firefox 因此可用。VP9 流内分辨率可变（keyframe 处），设计里请注明是否沿用（先要求初始 S_FMT ≥ 首帧尺寸；VP9 同流换分辨率列为后续）。

## 1. 任务：读码 + 设计 VP9 Profile 0 解码
产出 **`docs/m14-video/VP9-DESIGN.md`**（中文 + 关键英文标识；结构可对照 `HEVC8-DESIGN.md`），至少包含：
1. **固件/协议事实核查**：
   - Ravelin HFI Gen2 的 VP9 打开方式：`PROP_CODEC` 取值（对照 HEVC 的 `HFI_VIDEO_CODEC_HEVC(0x2000)->3` 推 VP9；`iris_hfi_gen2_command.c`
     里 `HFI_CODEC_DECODE_VP9=5` 与 `PROP_CODEC` 的关系；用 `venus.mbn` 字符串/iris 定义交叉验证）、以及 `dec_input_config_params_vp9` /
     `dec_output_prop_vp9`（iris 平台数据表里的具体 HFI 属性 ID/值）哪些适用于 Ravelin 2.6（`venus.mbn` 是否含相应字符串/命令）。
   - VP9 需要的 `PROP_*`：分辨率、stride、colour、bit depth（拒绝 profile 2/3 10-bit，返回明确错误）、profile/level（VP9 profile 0；
     是否要设 PROP_PROFILE/PROP_LEVEL）、`HFI_PROP_CODED_FRAMES`（VP9 不支持 interlace——是否必须发/值多少）、`PROP_PICTURE_TYPE`
     （固件日志提到 `Picture Type I required in HFI_PROPERTY_PARAM_VDEC_PICTURE_TYPE_DECODE`——VP9 是否需要/何时发）、
     以及是否要发 `PROP_OPB_ENABLE`/`PROP_COMV_BUFFER_COUNT` 等（对照 HEVC 设计里的“0 命中”结论核对）。
   - **码流/包格式**：Annex-B 还是 raw VP9 frames / IVF？superframe（一个 compressed buffer 多个 sub-frame）由固件解析还是 host 拆？
     固件字符串 `VENUS_VPP_SE_ENC_H264E_VPXE_SLICE_CFG`/`ETB`/`sizeOfSubFramesInSuperFrame` 的线索；`CMD_VP9_PARSE_HEADER` /
     `CMD_VP9_SUPERFRAME_PARSING` 是否只是固件内部流程；host 是否要设置“每 ETB 一个 frame”等；
   - **DPB / 输出**：VP9 参考帧更新（alt-ref、show_existing_frame、intra_only/keyframe）、无 B 帧重排（PTS 单调）、
     输出 NV12 8-bit、coded 对齐/crop（VP9 常见 640×360 等非 16 倍数尺寸）、`PSC/settings_change` 语义（首帧 + 流内换分辨率）、
     DRAIN/EOS/flush、错误恢复是否与 H.264 相同；
   - **内部缓冲（golden 尺寸）**：VP9 需要哪些内部 buffer（对照 H.264 的 `start_input`/`scratch()`：`BUF_PERSIST`、COMV、DPB、
     以及 HEVC 设计列出的 5 项），公式/参考（iris vp9 platform data、固件 FP）、预估 720p/1080p 内存；是否需要 stage 值。
2. **从 H.264 路径到 VP9 的差异清单**（逐文件/函数）：
   - `hfi_gen2_dec.c`：`venus_gen2_dec_open()`（codec 校验/参数）、`set_stage()`、`start_input()`（VP9 的 PROP 序列/initial buffers）、
     `scratch()`（VP9 公式/常量）、`settings_change()`、`buffer_done()`（VP9 的 picture type/超帧多帧 done?）、`decode_reply()`、
     `venus_gen2_dec_start()`（capture 时的 DPB 数量/大小公式）；
   - `hfi_gen2.c/h`：是否需新增命令/PROP 定义常量；
   - `vdec.c`：`vdec_supported()` 放行 `V4L2_PIX_FMT_VP9`、`vdec_formats[]`（VP9 输出格式 + `V4L2_FMT_FLAG_DYN_RESOLUTION`）、
     `vdec_inst_init()`（`hfi_codec`/`fmt_out` 按 VP9 设置——注意 `vdec_inst_init()` 在 open 时按什么 codec 初始化？）、`vdec_s_sfmt` 同步
     `hfi_codec`、`vdec_enum_fmt`、以及 `vdec_ctrls`（VP9 profile/level 控件可留到阶段 3）；
   - 哪些可完全复用（PM/电源/多会话/热复用冷唤醒/recovery/事件/vb2 队列/测试框架/rpi-ffmpeg/Firefox 路径）。
3. **分阶段实施计划**（2–3 个小补丁/轮次，各可单独上机验收）：
   - 阶段 1：单帧（VP9 keyframe / intra_only，320×256，raw VP9/IVF 或 WebM 解码），`PASS codec=vp9 res=320x256 frames=1/1 pass=1/1 sha256_match=1/1`；
   - 阶段 2：多帧（≥24 帧、I+P、含 alt-ref/show_existing_frame 的常规流、640×360、热复用/冷唤醒 3-pass、10-bit profile 2 拒绝）；
   - 阶段 3：720p/1080p、GStreamer（`v4l2vp9dec` 若在 good，或用 fakesink）、ffmpeg `vp9_v4l2m2m`（stock / rpi）、mpv、以及 **Firefox**
     验证（`v4l2test` 出现 `VP90`、`UseVP9HwDecode`、本地 WebM 网页 `V4L2 Got one frame output`、截图/CPU；如可行再试在线 VP9 来源）。
   - 每阶段：改动文件/函数名、新增 trace（`venus_core.trace_probe` 默认关）、新测试程序（建议 `tools/m14-venus-vp9.c` 或扩展现有
     `m14-venus-multiframe.c` 加 codec 参数 + 素材）、Operator 上机验收命令/期望输出、回退/风险。
4. **测试素材**（设备已确认有 `libvpx-vp9` 编码器 + `vp9` 软解 + `vp9parse`/`vp9dec`）：
   - 生成命令：`ffmpeg -f lavfi -i testsrc2=size=WxH:rate=30:duration=2 -c:v libvpx-vp9 -profile:v 0 -pix_fmt yuv420p -g 30
     -b:v 1M -auto-alt-ref 0 …`（阶段 1/2 先用 `-auto-alt-ref 0` 的简单 I+P；阶段 2 再加 `-auto-alt-ref 1 -lag-in-frames 25` 的 alt-ref 流；
     容器：WebM MP4? VP9 用 WebM/IVF/Annex-B；给出 `-f ivf` 与 `.webm` 两种，以及提取 raw VP9 帧的办法）；
     负向：`-profile:v 2 -pix_fmt yuv420p10le`（10-bit 必须拒绝且不挂死）。
   - 校验：沿用 `m14-venus-multiframe.c` 的逐帧 NV12 SHA-256 参考法（软解 `ffmpeg -c:v vp9 -pix_fmt nv12`）；或 framemd5。
5. **风险 / 未知点 / 需要 Operator 上机做的只读实验清单**（编号 E1…，每条：目的/命令/期望，例如：
   trace_probe=1 喂 VP9 首帧看 `T2r5 OPEN` 是否接受 VP9 codec、FWDBG 打印出的内部 buffer golden 尺寸、PSC 对齐行为、
   VP9 10-bit 拒绝路径、`sizeOfSubFramesInSuperFrame` superframe 行为等）。

## 2. 约束 / 红线
- **只读 + 写设计文档**：不改内核源码/补丁、不改 DTS/固件/构建脚本/rootfs、不碰设备、不 commit/push。只写
  `docs/m14-video/VP9-DESIGN.md`（可加小分析脚本放 `out/tmp/`）。
- 不碰 AV1、HEVC（设计已留档）、10-bit、编码。
- 结论要有依据（文件/行号/字符串/日志/参考实现），不确定就写「待验证实验」不要猜。
- 文档中文 + 关键英文日志；工作流见 `docs/workflow/README.md`、`docs/workflow/CHECKLIST.md`。

## 3. 交付物 / 回报模板
交付：`docs/m14-video/VP9-DESIGN.md`（第 1 节 5 项齐全）。
```
结果：VP9 8-bit 设计文档已完成（路径）
关键结论（10 行内）：
  - 固件对 VP9 8-bit 的支持证据/上限（profile/level、最大分辨率；有无 fuse/SKU 限制字符串）
  - Ravelin HFI Gen2 的 VP9 PROP_CODEC 值/需发 PROP 清单（各带依据：venus.mbn 字符串 / iris Gen2 / HEVC8-DESIGN 对照）
  - 码流/超帧/DPB/PSC 语义要点
  - 与 H.264 路径的差异点（文件/函数级）+ 需新增内部缓冲（golden 尺寸依据）
  - 分阶段实施计划（阶段→改动→测试→验收 PASS 行格式）
  - 测试素材生成方案（libvpx-vp9 命令、raw/IVF/WebM）
  - 需要 Operator 上机做的只读实验清单（编号，每条：目的/命令/期望）
风险 / 未决：
```

## 4. 参考速查
| 内容 | 路径 |
|---|---|
| HEVC 8-bit 设计（留档，结构可对照） | `docs/m14-video/HEVC8-DESIGN.md` |
| M14 现状/HANDOFF | `docs/m14-video/HANDOFF.md`、`docs/m14-video/PLAN.md`、`docs/STATE-20261227.md` |
| H.264 Gen2 驱动实现 | `kernel/patches-build/extra/0018..0027-*.patch`；内核树 `drivers/media/platform/qcom/venus/{hfi_gen2.c,hfi_gen2.h,hfi_gen2_dec.c,hfi_gen2_dec.h,vdec.c,pm_helpers.c,hfi_venus.c}` |
| 主线 iris Gen2（VP9 参考） | `drivers/media/platform/qcom/iris/{iris_hfi_gen2_command.c,iris_hfi_gen2_defines.h,iris_platform_common.h,iris_platform_vpu3x.c,iris_ctrls.c,iris_vdec.c}` |
| 固件 | `firmware/qcom/venus-7.0/venus.mbn`（`strings` 可读） |
| 用户态 / Firefox 验证方法 | `docs/workflow/reviews/M14-T3-r1-review.md`、`M14-T4-rpi-ffmpeg-review.md`；`tools/build-rpi-ffmpeg.sh`、`tools/rpi-ffmpeg-sky-dims.patch` |
| 多帧测试工具（可参考/扩展） | `tools/m14-venus-multiframe.c` |
| 工作流/验收清单 | `docs/workflow/README.md`、`docs/workflow/CHECKLIST.md` |
