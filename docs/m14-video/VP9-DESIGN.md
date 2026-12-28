# M14-T4：SM4450 / AR50-Lite VP9（Profile 0，8-bit）硬件解码设计方案

> **文档状态**：设计完成（只读调研，未改动内核/补丁/固件/设备）  
> **适用范围**：Redmi 12 5G（`sky`，SM4450 / AR50-Lite），固件 `firmware/qcom/venus-7.0/venus.mbn`（`video-firmware.2.6-466e8c…`，1,860,200 B），基于已验收的 H.264 8-bit HFI Gen2 解码后端（补丁 `0018..0027`）及已烘焙的 `/opt/ffmpeg-venus`（rpi-ffmpeg 7.1.6）+ Firefox V4L2-M2M/DRM_PRIME 通路。  
> **严格边界**：**仅覆盖 VP9 Profile 0（8-bit 4:2:0，线性 NV12 输出）硬件解码**；不包含 AV1（固件无实现）、HEVC（设计已留档于 `docs/m14-video/HEVC8-DESIGN.md`）、10-bit（Profile 2 / P010 / TP10）及编码。

---

## 1. 固件与 HFI Gen2 协议事实核查（只读证据）

### 1.1 固件能力、平台上限与 SKU/Fuse 门控核对

1. **固件内含完整 VP9 解码流水线（`venus.mbn` 静态核查，125 处 VP9/VPX 匹配）**
   - **源文件模块**：`vpx_decoder.c`（`0x10bd5c`）、`vfw_vpx_parse_hdr.c`（`0x10ea78`）、`vfw_vpx_top.c`（`0x10eaac`）、`vfw_swi_vp9d.c`（`0x11af20`）、`vp9d`（`0x10f1ec`）。
   - **入口与核心函数**（`0x10d9c4..0x10dc34`、`0x11aee4..0x11b774`）：`vpxDec_Initialize`、`vp9Dec_Start`、`vp9Dec_QBuf`、`vp9Dec_Resume_c2`、`vp9Dec_SetIntProperty_c2`、`vp9DecSendIPSC`、`vp9DecSendOPSC`、`vp9DecPopulateDPBList`、`vpxDec_ParseForSuperFrame`、`vpxDec_GetSuperframeHeader`、`VenusParseVP9FrmHdr`、`dx_vpxDecVP9DecodeFrameTag`、`vpxDec_BSEDriver`、`vpxDec_VPPDriver`（含 `Direct Mode` 与 `Two Stage Mode`）、`vpxDec_ProcessFlush_c2`、`vpxDec_ReleaseRefBufferOutput`。
   - **无 SKU / Core Fuse 禁用字符串（优于 HEVC）**：全固件扫描 `not supported in this core` 仅命中 `0x10b0d8`（HEVC 独有），**VP9 为 0 处 `VP9/VPX is not supported in this core` 或 `Unsupported VP9`**（仍需通过实验 E1 首帧实证硬件行为）。

2. **`codecs=5 / dec=0x6002` 与 AR50-Lite 能力上限**
   - `drivers/media/platform/qcom/venus/hfi_platform_v4.c:292-310` 的 `caps_lite[2]`（`HFI_VIDEO_CODEC_VP9 = 0x4000`，`VIDC_SESSION_TYPE_DEC`）已预置完整能力表：
     | 能力项 | 范围 / 上限 | 说明 |
     |---|---|---|
     | `FRAME_WIDTH` / `FRAME_HEIGHT` | `128 .. 1920`（step 1/2） | **最大 1080p，无 4K** |
     | `MBS_PER_FRAME` | `64 .. 8160` | `1920 × 1088 / 256 = 8160`，与 `hfi_gen2_dec.c:296` 一致 |
     | `MBS_PER_SECOND` | `64 .. 244800` | 1080p@30（`sm4450_res.max_load = 352800` 约 1080p@43–60） |
     | `BITRATE` / `FRAMERATE` | `<= 60 Mbps` / `<= 120 fps` | `MAX_VIDEOCORES = 1`（单核单 pipe） |
     | 频率表 `codec_freq_data_lite` | `{ V4L2_PIX_FMT_VP9, DEC, 440, 0, 440 }` | `hfi_platform_v4.c:409` **已预置** |
   - **Profile / 位深 / 色彩采样约束**（`venus.mbn` 字符串）：
     - `0x11b1e4`：`422/444 not supported`（拒绝 Profile 1/3）；
     - `0x11b2e0`：`RGB not supported in profile 0`；
     - `0x10e9b4`：`Unsupported configuration %d x %d, BIT_DEPTH : %d` + `"DX 10 bit linear not supported"`（线性 NV12 仅支持 8-bit Profile 0；Profile 2 10-bit 必须在 V4L2 控件与 PSC 双重拒绝）。

---

### 1.2 Ravelin HFI Gen2 VP9 协议与 `PROP_*` 核对

交叉比对 `venus.mbn`（32-bit LE 常量 + 字符串表）、主线 `drivers/media/platform/qcom/iris/iris_hfi_gen2_{defines.h,c,command.c,response.c}` 及 `HEVC8-DESIGN.md`：

#### A. Codec ID（`PROP_CODEC = 0x03000100`, `PAY_ENUM = 9`, port `0`）

| 符号 | 值 | 依据 |
|---|---|---|
| `HFI_CODEC_DECODE_AVC` | `1` | `iris_hfi_gen2_defines.h:191`，现有 H.264 实测通过 |
| `HFI_CODEC_DECODE_HEVC` | `3` | `iris_hfi_gen2_defines.h:193` |
| **`HFI_CODEC_DECODE_VP9`** | **`5`** | `iris_hfi_gen2_defines.h:195` + `iris_hfi_gen2_command.c:763`（`V4L2_PIX_FMT_VP9 -> HFI_CODEC_DECODE_VP9 = 5`；`venus.mbn` 有 5 处 `0x03000100` LE 引用） |

> **两套常量映射**：`venus` 内部 `hfi.c:41` `to_codec_type(V4L2_PIX_FMT_VP9)` 返回 legacy 掩码 **`HFI_VIDEO_CODEC_VP9 = 0x4000`**（`hfi_helper.h:248`）；在 `venus_gen2_dec_open()` 中须映射为 Gen2 枚举值 **`5`** 发送 `PROP_CODEC`。

#### B. VP9 会话属性 `PROP_*` 清单（对照 H.264 / `iris` `sm8550_vdec_input_config_param_vp9`）

`iris_hfi_gen2.c:1810-1817` 的 `sm8550_vdec_input_config_param_vp9[]`（**仅 6 项，比 H.264 更精简**）与 `sm8550_vdec_subscribe_output_properties_vp9[]`（L1866，**仅 `HFI_PROP_PICTURE_TYPE` 1 项**）对照 `venus.mbn` 核查如下：

| 宏名 | ID | `venus.mbn` 证据 | H.264 状态 | VP9 Profile 0 行为与载荷 |
|---|---|---|---|---|
| `PROP_CODEC` | `0x03000100` | 5 次 LE / `0x1115dc` | 已用 (`1`) | **改为 `5`** (`PAY_ENUM`, port `0`) |
| `PROP_COLOR` | `0x03000101` | 2 次 LE / `0x1152b4` | 已用 (`1`=NV12) | **复用 (`1`=NV12)** (`PAY_U32`, `PORT_RAW`) |
| `PROP_SECURE` | `0x03000102` | 3 次 LE | 已用 (`0`) | **复用 (`0`)** (`PAY_U32`, port `0`) |
| `PROP_RESOLUTION` | `0x03000103` | 3 次 LE / `0x108c24` | 已用 (`ALIGN16`) | **复用 (`ALIGN16`)**（`iris_hfi_gen2_command.c:186`：仅 HEVC 用 32，VP9 与 H.264 均用 16；`PAY_U32`, 双端口 + PSC） |
| `PROP_STRIDE` | `0x03000104` | 2 次 LE / `0x1152cc` | 已用 | **复用** (`ALIGN(w,128)` / `ALIGN(h,32)`, `PAY_U64`, `PORT_RAW`) |
| `PROP_CROP` | `0x03000105` | 3 次 LE / `0x108c50` | 已用 | **复用**（`PORT_BS` 初值 `{0x10001, 0x10001}` 强制首次 PSC；`PAY_PACK64`） |
| `PROP_PROFILE` | `0x03000107` | 4 次 LE / `0x108c74` | 已用 (`0`) | **复用（VP9 V4L2 enum）**：初值 `0` (`V4L2_MPEG_VIDEO_VP9_PROFILE_0`)；`PORT_BS` 用 `PAY_ENUM`，`PORT_RAW` 用 `PAY_U32`；PSC 校验 `== 0` |
| `PROP_LEVEL` | `0x03000108` | 4 次 LE / `0x108c90` | 已用 (`11`) | **复用（VP9 V4L2 enum）**：初值 `8` (`V4L2_MPEG_VIDEO_VP9_LEVEL_5_0`，与 `iris_hfi_gen2.c:110` 一致；注：VP9 码流头无显式 level 字段，通常回传默认值） |
| **`PROP_BIT_DEPTH`** *(新增)* | **`0x0300010f`** | **1 次 LE / `0x108cc8`** | 未使用 | **VP9 必需**（`iris_hfi_gen2.c:1813`）：初值 `0x00080008` (`(8<<16)\|8`, `PAY_U32`, 双端口)；PSC 强制校验 `dec->bit_depth == 0x00080008`，否则返回 `-EOPNOTSUPP` 拒绝 Profile 2 10-bit |
| `PROP_STAGE` | `0x0300010a` | 3 次 LE / `0x11521c` | 已用 (`1`/`2`) | **复用**：`w*h <= 1280*720 ? 1 : 2`（`venus.mbn` `0x10e934` `"Switching to 2 stage Mode"` / `"Switching to Direct Mode"` 证实 VP9 支持两级 stage） |
| `PROP_MAX_COUNT` | `0x03000123` | 2 次 LE | 已用 (`32`) | **复用** (`VIDEO_MAX_FRAME = 32`) |
| `PROP_MIN_COUNT` | `0x03000124` | 1 次 LE / `0x108cf4` | 已用 (`4`→PSC) | **VP9 初值建议 `9`**（`iris_vpu_buffer.c:2068`，8 个参考槽 + 1 当前帧）；PSC 回读固件值（固件 `0x10e9f0` 可增至 `Max(11)`） |
| `PROP_ORDER` | `0x0300015b` | 字符串存在 | 已用 (`0`) | **复用 (`0`)**（VP9 无 B 帧，显示顺序 == 解码顺序） |
| `PROP_PICTURE` | `0x03000162` | 3 次 LE | 已用（`PORT_RAW` 订阅） | **复用**（`iris_hfi_gen2.c:1867`）；**注意**：固件 `0x107638` 的 `"vpxDec_SessionSetProperty - Picture Type I requred in HFI_PROPERTY_PARAM_VDEC_PICTURE_TYPE_DECODE"` 属于 **legacy Gen1 缩略图/仅解 I 帧属性**，并非 Gen2 `PROP_PICTURE`，**无需下发** |
| `PROP_DEFAULT_HEADER` | `0x03000168` | 字符串存在 | 已用 (`0`) | **复用 (`0`)** |
| `PROP_NO_OUTPUT` / `PROP_SUBFRAME` | `0x0300016a` / `0x03000183` | 2 次 / 1 次 LE | 已用（`PORT_BS` 订阅） | **复用**（VP9 隐藏 alt-ref 帧不产 `BUF_RAW` 时固件经 `PROP_NO_OUTPUT` 标记） |
| ~~`PROP_CODED`~~ | `0x03000120` | `0x10bda8` `"HFI_PROP_CODED_FRAMES: no interlace support for VP9"` | H.264 用 | **VP9 省略**（`sm8550_vdec_input_config_param_vp9[]` 不含此项；VP9 标准本身无隔行扫描，不发可避免任何非 1 告警） |
| ~~`PROP_POC` / `PROP_TIER` / `PROP_SIGNAL`~~ | `0x128/0x109/0x155` | — | H.264/HEVC 用 | **VP9 省略**（均不在 `sm8550_vdec_input_config_param_vp9[]` 中） |
| ~~`PROP_OPB_ENABLE` / `PROP_COMV_BUFFER_COUNT`~~ | `0x184` / `0x193` | **0 次 LE / 0 条字符串** | 未使用 | **不要发送**（与 HEVC8-DESIGN 结论一致，Ravelin 2.6 无此二属性） |

---

### 1.3 码流格式、Superframe、DPB / Alt-Ref 与 PSC / EOS 语义核查

1. **码流格式与 Superframe（无需 host 拆包，直接透传 raw VP9 帧或 Superframe）**
   - V4L2 `V4L2_PIX_FMT_VP9` 的每个 OUTPUT 缓冲承载 **1 个原始 VP9 帧（raw frame，无 IVF 12 字节帧头，也无 Annex-B 起始码）** 或 **1 个 VP9 Superframe**（多个子帧拼接，尾部带 `0xC0..0xDF` superframe index marker）。
   - `rpi-ffmpeg` 实查（`/root/ffmpeg-build/rpi-ffmpeg/libavcodec/v4l2_m2m_dec.c:1482`）：`M2MDEC(vp9, "VP9", AV_CODEC_ID_VP9, NULL);` — **不挂任何 BSF**，直接把 WebM/IVF demuxer 输出的 AVPacket（单帧或 superframe）送入 V4L2 OUTPUT 缓冲。
   - `venus.mbn` 静态实证固件内部完整处理两种形态：
     - 普通单帧（`0x10cec4`）：`"this is not a superframe. treat as 1 frame per ETB. Not a super frame,reset sub-frame parameters"`；
     - Superframe（`0x10ce70` / `0x10ce18` / `0x10d9a0`）：`vpxDec_ParseForSuperFrame` → `"** Frame #%d is SUPER_FRAME length %d , sub frames %d size magnitude of %d bytes **"` → `pDec->sizeOfSubFramesInSuperFrame[%d]`；
     - `CMD_VP9_SUPERFRAME_PARSING`（`0x11af30`）与 `CMD_VP9_PARSE_HEADER`（`0x11b150`）均位于 `vfw_swi_vp9d.c`，是固件驱动 VSP/CCE 硬件的内部微命令，**host 侧不需要发送任何额外 HFI 命令**。
   - **裸 V4L2 测试工具注意**：读取 `.ivf` 文件时必须剥掉 32 字节 IVF 文件头与每帧 12 字节帧头（`u32 size + u64 pts`），仅把裸 payload 拷贝进 OUTPUT 缓冲。

2. **DPB 参考槽、Alt-Ref、`show_existing_frame` 与无 B 帧重排**
   - VP9 无 B 帧、无 POC 重排，输出帧顺序与显示顺序一致（PTS 单调递增）。
   - **Alt-Ref 隐藏帧（`show_frame = 0`）与 `show_existing_frame`（SEF）**：
     - 固件字符串确认全部硬件/固件内建支持：`0x10c6b8` `"->refresh_alt_ref_frame %d"`、`0x11b234` `"VP9: Frame %d is Show Existing Frame. Frame id to show %d"`、`0x11b308` `"VP9: Frame %d is Intra only Frame"`、`0x11b544` `"PARSED Frame%d: KEY_FRAME=%d W=%d H=%d SEF=%d bShowFrame=%d intra_only=%d"`。
     - 当单个 `BUF_BS` 为隐藏 alt-ref 帧（非 superframe）时，固件只更新内部 DPB 参考槽并归还 `BUF_BS`（不消耗 `BUF_RAW`）；当为 superframe（1 个隐藏 alt-ref + 1 个可见帧）时，固件归还 1 个 `BUF_BS` + 1 个 `BUF_RAW`。现有 `hfi_gen2_dec.c` 的 `slots[0]`（BS）与 `slots[1]`（RAW）完全解耦，天然支持 1:0 / 1:1 / 1:N 完成关系。
   - **DPB 最小数量陷阱（重要！）**：
     - VP9 规范最多持有 8 个参考帧槽，加上当前解码与流水线并发，固件需要 **9–11** 个 `BUF_DPB`。
     - `venus.mbn` `0x10e9f0` 存在 `"FW min output count increased to Max(11), refresh_frame_flags=0x%x"`；同时 `venus/vdec.c:1714-1716` 已有历史 quirk：`if (inst->hfi_codec == HFI_VIDEO_CODEC_VP9) inst->fw_min_cnt = 11;`（影响 `V4L2_CID_MIN_BUFFERS_FOR_CAPTURE`，让用户态分配 ≥11 个 CAPTURE 缓冲）。
     - 在 `hfi_gen2_dec.c` 中：`dec->count` 初始值对 VP9 设为 `9`（同 `iris_vpu_buffer.c:2068`）；收到 PSC 后按固件返回的 `PROP_MIN_COUNT`（`9..11`，均 `<= MAX_DPB=18`）分配 `BUF_DPB`（并在实验 E1/E2 核实固件实际返回值是 `9` 还是 `11`，以及含 alt-ref 流中是否会中途上调至 `11`）。

3. **分辨率对齐、Crop、PSC、DRAIN/EOS 与流内换分辨率**
   - **输出布局（NV12 8-bit）**：与 H.264 完全一致：`stride = ALIGN(dec->width, 128)`、`lines = ALIGN(dec->height, 32)`、`sizeimage = stride * lines * 3 / 2`。
   - **非 16 倍数尺寸（如 `640×360`、`854×480`）**：核查 `vdec.c:215-238` `vdec_try_fmt_common()`：CAPTURE 侧保持 `pixmp->width` 不变（仅 clamp 至 `[128, 1920]`）、`pixmp->height = ALIGN(h, 32)`、`bytesperline = ALIGN(w, 128)`。因此只要初始 `S_FMT(OUTPUT)` ≥ 帧宽高，无论固件 PSC 回报 `640×360 (crop=0,0,0,0)` 还是 `640×368 (bottom_crop=8)`，`ev.width <= ALIGN(out_width, 16)`、`ev.height <= ALIGN(out_height, 16)` 以及 `setup_raw()` 的 `inst->width == dec->width && inst->height == lines` **均严格匹配**（将在实验 E2 实测确认）。
   - **DRAIN / EOS 与恢复**：固件含 `0x10cf28` `"EOS detected"`、`0x10cf38` `"VPx Decoder: EOS with ..."`、`0x10dbb4` `vpxDec_ProcessFlush_c2`，沿用 `CMD_DRAIN (0x01000007)` + `BUF_LAST (BIT(28))` 与 `0026` PM/恢复链路。
   - **流内换分辨率（Dynamic Resolution Change，DRC）**：
     - 沿用 `M14-T4-rpi-ffmpeg-review.md` 边界：阶段 1–3 **先要求初始 `S_FMT(OUTPUT)` ≥ 首帧编码尺寸**（`rpi-ffmpeg` 已通过 `tools/rpi-ffmpeg-sky-dims.patch` 传入 `avctx->width/height`，Firefox 可直接工作）。
     - VP9 常见流内分辨率变化（YouTube 自适应码率切分辨率，或在 keyframe 处变尺寸；固件字符串 `0x10ea3c` `"VPx Decoder: SEQ CHG, ... (%dX%d) -> (%dX%d)"` 与 `0x108164` `"Need bigger yuv buffer pool but cannot destroy pool since we hold required refs (vp9d)"`）涉及二次 PSC 与 `settings_change()` 当前的 `if (dec->changed) return -ERANGE` 限制，**列为后续 DRC 专项**，不在首轮 3 阶段强耦合。

---

### 1.4 VP9 内部缓冲区（Internal Buffers）配方与内存评估（重大差异！）

交叉核对 `iris/iris_vpu_buffer.{h,c}`（L93–104, 198–213, 408–508, 719, 774, 803, 827, 2197–2253）与 `venus/hfi_plat_bufs_v6.c`（L152–212, 329–354, 691–720, 1033–1043）发现 **VP9 与 H.264/HEVC 最大的结构差异**：

> **关键发现**：VP9 **不分配、不入队 `BUF_COMV (10)` 与 `BUF_NON_COMV (11)`**！  
> 依据：`iris_vpu_buffer.c:2203` `internal_buffer_count()` 对 `BUF_COMV` 仅给 H264/HEVC/AV1 返回 `1`（VP9 返回 `0`）；`iris_vpu_dec_non_comv_size()`（L796–808）对 VP9 返回 `0`。原因是 VP9 的 colocated MV 缓冲（`HFI_IRIS2/3_VP9D_COMV_SIZE = 8.50 MiB`）与概率表、frame info、tile offset **全部内置在 `BUF_PERSIST (12)` 中**！

VP9 仅需 **3 个输入内部缓冲**（`BUF_PERSIST`、`BUF_BIN`、`BUF_LINE`）+ **`BUF_DPB`**（`PORT_RAW`）：

1. **`BUF_PERSIST`（type `12`，port `0`，固定尺寸，与分辨率无关）**
   - 公式（`iris_vpu_buffer.c:199-213` `hfi_buffer_persist_vp9d()`，严格覆盖 `hfi_plat_bufs_v6.c:1033` 的 `9,068,288 B` 并包含 `VP9_FRAME_INFO_BUF_SIZE` 与 `HDR10_HIST`）：
     ```c
     #define VP9_COMV_SIZE (((8192 + 63) >> 6) * ((4320 + 63) >> 6) * 8 * 8 * 2 * 8) /* 8,912,896 B */
     u32 persist = ALIGN(36 * 3840, 256) +          /* 138,240 B: 36 个概率表 */
                   ALIGN(VP9_COMV_SIZE, 256) +       /* 8,912,896 B: 8K 封顶 colocated MV */
                   ALIGN(34, 256) +                  /* 256 B: MAX_SUPERFRAME_HEADER_LEN */
                   ALIGN(3 * 128, 256) +             /* 512 B: VP9_UDC_HEADER_BUF_SIZE */
                   ALIGN(32 * 512, 256) +            /* 16,384 B: 32 * CCE_TILE_OFFSET_SIZE */
                   ALIGN(32 * 6144, 256) +           /* 196,608 B: 32 * VP9_FRAME_INFO_BUF_SIZE */
                   4096;                             /* HDR10_HIST_EXTRADATA_SIZE */
     /* 固定合计 = 9,268,992 B (8.84 MiB) */
     ```

2. **`BUF_BIN`（type `7`，`PORT_BS`）**
   - 公式（`iris_vpu_buffer.c:93-104` `hfi_buffer_bin_vp9d`，`num_vpp_pipes = 1`，与 `hfi_plat_bufs_v6.c:329` 一致）：
     ```c
     u32 yuv  = ALIGN(w, 16) * ALIGN(h, 16) * 3 / 2;
     u32 base = max_t(u32, yuv, (1280 * 736 * 3) >> 1); /* BIN_BUFFER_THRESHOLD = 1280*736 */
     u32 bin  = ALIGN(base * 1 / 2 * 2, 256) +          /* HDR budget 1/2 * concurrency 2 = 1x */
                ALIGN(base * 3 / 2 * 2, 256);           /* RES budget 3/2 * concurrency 2 = 3x */
     /* 合计 = 4 * max(yuv, 1280*736*3/2) */
     ```

3. **`BUF_LINE`（type `8`，`PORT_BS`）**
   - 公式（`iris_vpu_buffer.c:408-508` `hfi_buffer_line_vp9d`，`is_opb = true`，`num_vpp_pipes = 1`）：
     ```c
     u32 w8_64 = ALIGN(ALIGN(w, 8), 64);
     u32 fe_l  = max3(((h + 15) >> 4) * 64, ((h + 31) >> 5) * 64, ((h + 63) >> 6) * 64);
     u32 se_l  = max3(((h + 15) >> 4) * 16, ((h + 31) >> 5) * 16, ((h + 63) >> 6) * 16);
     u32 vsp_t = ((w8_64 >> 6) * 64 * 8) + 256;
     u32 fe_tc = (ALIGN(w, 64) + 8) * 10 * 2;
     u32 recon = ALIGN((ALIGN(h, 8) / 2) * 64, 32);
     u32 se_t  = ((w + 15) >> 4) * 64;
     u32 pe_t  = (w8_64 >> 6) * 176;
     u32 fe_td = (w8_64 + 8) * 10 * 2;
     u32 qp    = DIV_ROUND_UP(w, 64) * DIV_ROUND_UP(h, 64) * 128;
     u32 top   = max_t(u32, ALIGN(ALIGN(w, 32) / 32 * 256, 256) + 31 * 256, 32 * ALIGN(h, 8));
     u32 llb   = ALIGN((ALIGN(h, 8) / 2) * 64, 32);
     u32 vpss  = top * 2 + llb * 2;
     u32 line  = ALIGN(fe_l, 256) + ALIGN(se_l, 256) + ALIGN(vsp_t, 256) +
                 ALIGN(fe_tc, 256) + 2 * ALIGN(recon, 256) + ALIGN(se_t, 256) +
                 ALIGN(pe_t, 256) + ALIGN(fe_td, 256) + ALIGN(qp, 256) +
                 vpss + 4096;
     ```

4. **`BUF_DPB`（type `6`，`PORT_RAW`）**
   - 单张尺寸与 H.264 8-bit 完全一致：`2 * venus_helper_get_framesz_raw(HFI_COLOR_FORMAT_NV12_UBWC, dec->width, dec->height)`，数量为 PSC 返回的 `dec->count`（9–11 张）。

#### 典型分辨率下的 VP9 内部缓冲速算表（比 HEVC 1080p 省 60%！）

| 分辨率 | `BUF_PERSIST` | `BUF_BIN` | `BUF_LINE` | `BUF_COMV` / `NON_COMV` | 输入内部缓冲合计 | 估算 `BUF_DPB` (`×11`) |
|---|---|---|---|---|---|---|
| `320×256` | 8.84 MiB | 5.39 MiB | 78.2 KiB | **0（不发）** | **14.31 MiB** | ~4.4 MiB |
| `640×360` | 8.84 MiB | 5.39 MiB | 119.0 KiB | **0（不发）** | **14.35 MiB** | ~9.0 MiB |
| `1280×720` | 8.84 MiB | 5.39 MiB | 242.0 KiB | **0（不发）** | **14.47 MiB** | ~31 MiB |
| `1920×1080` | 8.84 MiB | 11.95 MiB | 379.2 KiB | **0（不发）** | **21.16 MiB** | ~70 MiB |

---

## 2. 从 H.264 路径到 VP9 的差异清单（逐文件 / 逐函数）

### 2.1 可完全复用、无需修改的模块

| 文件 / 组件 | 复用依据 |
|---|---|
| `venus/hfi_gen2.c` / `hfi_gen2.h` | 系统初始化、应答解包与 `venus_gen2_dec_open(inst, codec)` 签名完全通用，无需修改。 |
| `venus/hfi_venus.c` / `pm_helpers.c` | 队列读写、IRQ、suspend/resume、`VCODEC0` 电源域（`0026`）、热复用/冷唤醒、错误恢复完全 codec 无关。 |
| `venus/hfi.c` / `helpers.c` / `hfi_platform_v4.c` | `to_codec_type(V4L2_PIX_FMT_VP9) -> HFI_VIDEO_CODEC_VP9 (0x4000)`、`venus_helper_check_codec()`、`venus_helper_get_framesz()`、`caps_lite[2]`、`codec_freq_data_lite` 均已原生支持 VP9。 |
| `venus/vdec.c`（大部分） | `vdec_formats[VENUS_FMT_VP9]`（L65–70，已带 `V4L2_FMT_FLAG_DYN_RESOLUTION`）、`vdec_gen2_start/release`、`vdec_gen2_wait_reconf`（`0027`）、vb2 队列、DRAIN/EOS、`vdec_event_change()`（L1715 已有 `fw_min_cnt = 11` for VP9）。 |
| `/opt/ffmpeg-venus` & Firefox 包装 | `rpi-ffmpeg` 已编译 `vp9_v4l2m2m`（带 `DRM_PRIME` + `rpi-ffmpeg-sky-dims.patch` 传宽高 + `check_profile()` 检查 `V4L2_CID_MPEG_VIDEO_VP9_PROFILE`）；`/usr/bin/firefox-esr` 已注入 `LD_LIBRARY_PATH`；`v4l2test` 检测到 `VP90` 后自动开启 `UseVP9HwDecode`。 |

### 2.2 需要修改的文件与函数清单

| 文件 | 函数 / 位置 | 当前行为（仅 H.264） | VP9 Profile 0 修改方案 | 所属阶段 |
|---|---|---|---|---|
| `venus/vdec.c` | `vdec_supported()` (L116–121) | 仅放行 `H264` 与 `NV12` | 增加 `fmt->pixfmt == V4L2_PIX_FMT_VP9`（`v4l2test` 枚举 `V4L2_OUTPUT_FMTS` 将由 `H264` 变为 `H264 VP90`） | 阶段 1 |
| `venus/vdec.c` | `vdec_s_fmt()` (L428) | 仅更新 `inst->fmt_out = fmt`，未同步 `inst->hfi_codec`（`vdec_inst_init()` 在 open 时默认设为 `H264`，保持不变以兼容不设 OUTPUT 直接查默认格式的用户态） | 在 `OUTPUT_MPLANE` 分支同步 `inst->hfi_codec = to_codec_type(fmt->pixfmt)`，确保 `STREAMON` 前的 `caps` 查询与 `vdec_event_change()` 的 `inst->hfi_codec == HFI_VIDEO_CODEC_VP9` 判断一致 | 阶段 1 |
| `venus/vdec_ctrls.c` | `vdec_ctrl_init()` (L152–165) | 已注册 `V4L2_CID_MPEG_VIDEO_VP9_PROFILE`（但 `max=PROFILE_3, skip_mask=0`，错误地宣称支持 Profile 1/2/3！）与 `VP9_LEVEL`（`max=6_2`） | **关键防呆（直接影响 Firefox/rpi-ffmpeg！）**：当 `inst->core->res->hfi_gen2` 时，将 `V4L2_CID_MPEG_VIDEO_VP9_PROFILE` 限制为仅 `PROFILE_0`（`max = V4L2_MPEG_VIDEO_VP9_PROFILE_0`），`VP9_LEVEL` 限制为 `max = V4L2_MPEG_VIDEO_VP9_LEVEL_4_1`（或 `5_0`）。这样 `rpi-ffmpeg` `check_profile()`（`v4l2_m2m_dec.c:848,874`）在遇到 YouTube 10-bit Profile 2 HDR 流时会在 `VIDIOC_QUERYMENU(2)` 阶段就立刻优雅回退软解，不碰 `/dev/video1`！ | 阶段 1（建议提前，或阶段 2） |
| `venus/hfi_gen2_dec.c` | 宏定义区 (L22–74) | 无 `PROP_BIT_DEPTH`、`CODEC_DEC_AVC/VP9`、`BIT_DEPTH_8` | 新增：`PROP_BIT_DEPTH 0x0300010f`、`CODEC_DEC_AVC 1`、`CODEC_DEC_VP9 5`、`BIT_DEPTH_8 ((8 << 16) \| 8)` | 阶段 1 |
| `venus/hfi_gen2_dec.c` | `struct venus_gen2_dec` (L102–123) | 无 `codec`、`bit_depth` 字段 | 新增 `u32 codec;`、`u32 bit_depth;`（辅助内联 `is_vp9(dec)`） | 阶段 1 |
| `venus/hfi_gen2_dec.c` | `venus_gen2_dec_open()` (L281–322) | L287 仅允许 `HFI_VIDEO_CODEC_H264`；L300 `count=4`；L301 `level=11`；L316 写死 `PROP_CODEC=1` | 1) 放行 `HFI_VIDEO_CODEC_H264` 与 `HFI_VIDEO_CODEC_VP9`；<br>2) `dec->codec = codec`，`dec->bit_depth = BIT_DEPTH_8`；<br>3) VP9 初值：`dec->count = 9`、`dec->profile = 0` (`PROFILE_0`)、`dec->level = 8` (`LEVEL_5_0`)；<br>4) `PROP_CODEC` 发送 `is_vp9 ? CODEC_DEC_VP9 : CODEC_DEC_AVC`；<br>5) `trace_probe` 打印 `AVC` / `VP9` | 阶段 1 |
| `venus/hfi_gen2_dec.c` | `start_input()` (L332–346) | L336 `BUF_PERSIST` 写死 `288 * 512` | 按 codec 分派：`is_vp9 ? 9268992 : (288 * 512)` | 阶段 1 |
| `venus/hfi_gen2_dec.c` | `scratch()` (L213–238) | 仅 H.264 4 项（`BIN/COMV/NON_COMV/LINE`） | 拆为 `scratch_avc()`（原逻辑）与 `scratch_vp9()`（按 §1.4 公式仅分配并入队 **`BUF_BIN` + `BUF_LINE`**，**跳过 `BUF_COMV` 与 `BUF_NON_COMV`**）；`trace_probe` 下打印字节数 | 阶段 1 |
| `venus/hfi_gen2_dec.c` | `subscribe()` (L240–279) | 仅 H.264 `change[]`（8 项，含 `PROP_CODED`/`PROP_POC`/`PROP_SIGNAL`） | 新增 `change_vp9[] = { 1, PROP_RESOLUTION, PROP_CROP, PROP_BIT_DEPTH, PROP_MIN_COUNT, PROP_PROFILE, PROP_LEVEL }`（6 项，完全对齐 `iris`）；VP9 下发 `PROP_RESOLUTION`、`PROP_CROP`、`PROP_BIT_DEPTH`（`PAY_U32`）、`PROP_MIN_COUNT`、`PROP_PROFILE`、`PROP_LEVEL`，跳过 `PROP_CODED`/`PROP_POC`/`PROP_SIGNAL` | 阶段 1 |
| `venus/hfi_gen2_dec.c` | `decode_reply()` (L765–795) | 未解析 `PROP_BIT_DEPTH`；批处理首遍仅记录最后一个 `PROP_PICTURE` | 1) `switch (pkt->type)` 增加 `case PROP_BIT_DEPTH: dec->bit_depth = data[0]; break;`；<br>2) 可顺手在第二遍遍历 `pkt` 时就地更新 `pic_type`（若单条消息含多帧 superframe `FBD` 则每帧对应各自 `PROP_PICTURE`） | 阶段 1 / 2 |
| `venus/hfi_gen2_dec.c` | `settings_change()` (L563–608) | 未校验 `bit_depth` / VP9 profile | 1) VP9 下强制校验 `dec->bit_depth == BIT_DEPTH_8 && dec->profile == V4L2_MPEG_VIDEO_VP9_PROFILE_0`，不满足则 `dev_warn_ratelimited` 并返回 `-EOPNOTSUPP`（纵深防御 10-bit Profile 2 / 4:2:2 Profile 1）；<br>2) `trace_probe` 的 `PSC` 行追加 `codec=%s prof=%u lvl=%u bd=%#x` | 阶段 1 |
| `venus/hfi_gen2_dec.c` | `venus_gen2_dec_start()` (L375–413) | 按 `dec->count` 分配 `BUF_DPB` | 保持按 `dec->count` 分配（阶段 1/2 观察 E1/E2 固件返回的 `min` 值；若发现部分流首帧报 `9` 而后续需要 `11` 且触发池不足，再评估 `max_t(u32, dec->count, 11)`） | 阶段 1 / 2 |

---

## 3. 分阶段实施计划（3 个独立可验收小补丁）

每阶段均保持 H.264 零回归（`m14-venus-multiframe` 3-pass + `ffmpeg h264_v4l2m2m` + Firefox H.264），可单独回退。

### 阶段 1（补丁 `0028`）：VP9 Profile 0 协议打通 + 单帧位精确验证

- **改动文件/函数**：
  - `venus/vdec.c`：`vdec_supported()`、`vdec_s_fmt()`；
  - `venus/vdec_ctrls.c`：`vdec_ctrl_init()`（Gen2 下收紧 `VP9_PROFILE` 仅 `PROFILE_0`、`VP9_LEVEL` 至 `LEVEL_4_1/5_0`）；
  - `venus/hfi_gen2_dec.c`：`venus_gen2_dec_open()`、`start_input()`、`scratch()`（新增 `scratch_vp9()`）、`subscribe()`、`decode_reply()`、`settings_change()`。
- **新增 `trace_probe=1` 诊断日志**（默认 `N` 关闭）：
  - `T2r5 OPEN sid=%x VP9 %ux%u`
  - `T2r5 SCRATCH_VP9 sid=%x persist=%u bin=%u line=%u`
  - `T2r5 PSC sid=%x coded=%ux%u crop=%u,%u,%u,%u min=%u prof=%u lvl=%u bd=%#x`
- **测试工具**：新增 `tools/m14-venus-vp9.c`（基于 `tools/m14-venus-multiframe.c` 精简/改造，支持解析标准 `.ivf` 文件：跳过 32B IVF 文件头，逐帧读 12B 帧头 `(size, pts)` 并将原始 VP9 帧或 superframe payload 送入 `V4L2_PIX_FMT_VP9` OUTPUT 缓冲，输出 NV12 去 padding 后逐帧比对参考 SHA-256；支持 `--frames N`、`--passes N`）。
- **Operator 上机验收命令**：
  ```bash
  v4l2-ctl -d /dev/video1 --list-formats-out
  /usr/lib/firefox-esr/v4l2test -d /dev/video1
  echo 1 | sudo tee /sys/module/venus_core/parameters/trace_probe
  sudo dmesg -C
  ./venus-vp9 /dev/video1 /tmp/m14-vp9/clip_320x256_kf1.ivf /tmp/m14-vp9/clip_320x256_kf1.ref.nv12 320 256 --frames 1 --passes 1
  dmesg | grep -E 'T2r|FWDBG|venus|VP9|vpx|HFI_BUFFER'
  ```
- **期望验收输出（PASS 行格式）**：
  - `v4l2-ctl` 列出 `'VP90' (VP9, compressed)`；`v4l2test` 输出含 `V4L2_OUTPUT_FMTS: H264 VP90`；
  - `PASS codec=vp9 res=320x256 frames=1/1 pass=1/1 sha256_match=1/1`；
  - `dmesg` 无 `SESSION_ERROR` / `SYS_ERROR` / `insufficient memory`，可见 `T2r5 OPEN ... VP9` → `T2r5 PSC ... prof=0 bd=0x80008`。
- **回退 / 风险**：若固件对 VP9 要求 `BUF_COMV` 或 `BUF_NON_COMV` 或拒绝 6 项 `change_vp9[]`，从 `dmesg` `T2r5 error` / `FWDBG` 日志可立即定位并修正。

---

### 阶段 2（补丁 `0029`）：多帧 I+P、Alt-Ref / Superframe、640×360、热/冷 3-pass 与 Profile 2 拒绝

> 素材验收需区分 hidden alt-ref frame 与 `show_existing_frame`：即使两遍编码 clip 含 superframe / hidden frame，也不能据此推断含 show-existing。解析 superframe index 后应检查其每个 VP9 子帧头，并记录 show-existing 数量；该场景没有实际 show-existing 子帧时，不能记为此项通过。

- **改动文件/函数**：根据阶段 1 实测日志微调：
  - 若含 alt-ref / `show_existing_frame` 流触发 DPB 池不足或中途 `PROP_MIN_COUNT` 升至 11，在 `venus_gen2_dec_start()` / `settings_change()` 固定或对齐 `BUF_DPB` 数量（`9 -> 11`）；
  - 若 superframe 出现单条 HFI 消息带多包 `FBD`，在 `decode_reply()` 第二遍就地绑定 `PROP_PICTURE`；
  - 确认 `trace_probe=0`（默认）下 `dmesg` 零刷屏。
- **Operator 上机验收命令**：
  ```bash
  echo 0 | sudo tee /sys/module/venus_core/parameters/trace_probe
  # 1) 320x256 I+P（无 alt-ref，24 帧 / 2 GOP，热复用+冷唤醒 3-pass）
  ./venus-vp9 /dev/video1 /tmp/m14-vp9/clip_320x256_ip.ivf     /tmp/m14-vp9/clip_320x256_ip.ref.nv12     320 256 --passes 3
  # 2) 320x256 常规 alt-ref + superframe（60 帧 / 2 GOP，3-pass）
  ./venus-vp9 /dev/video1 /tmp/m14-vp9/clip_320x256_altref.ivf /tmp/m14-vp9/clip_320x256_altref.ref.nv12 320 256 --passes 3
  # 3) 640x360 非 16 倍数高 + alt-ref（60 帧 / 2 GOP，3-pass）
  ./venus-vp9 /dev/video1 /tmp/m14-vp9/clip_640x360_altref.ivf /tmp/m14-vp9/clip_640x360_altref.ref.nv12 640 360 --passes 3
  # 4) Profile 2 (10-bit) 负向拒绝 + 紧接恢复验证
  ./venus-vp9 /dev/video1 /tmp/m14-vp9/clip_320x256_p2_10bit.ivf /dev/null 320 256 --frames 2 --passes 1; echo "p2_rc=$?"
  ./venus-vp9 /dev/video1 /tmp/m14-vp9/clip_320x256_ip.ivf     /tmp/m14-vp9/clip_320x256_ip.ref.nv12     320 256 --passes 1
  # 5) H.264 回归
  ./venus-multiframe /dev/video1 clip_h264.h264 ref_h264.nv12 320 256
  ```
- **期望验收输出（PASS 行格式）**：
  - `PASS codec=vp9 res=320x256 mode=ip     frames=24/24 passes=3/3 sha256_match=72/72 pts_mono=ok`
  - `PASS codec=vp9 res=320x256 mode=altref frames=60/60 passes=3/3 sha256_match=180/180 pts_mono=ok`
  - `PASS codec=vp9 res=640x360 mode=altref frames=60/60 passes=3/3 sha256_match=180/180 pts_mono=ok`
  - `PASS codec=vp9_p2_reject expected_err=1 post_recovery_vp9_p0=ok`
  - `dmesg` 无 `T2r` 刷屏、无 `WD_TIMEOUT`、无 `SYS_ERROR`。

---

### 阶段 3（补丁 `0030`，视阶段 2 情况可免改内核直接验收）：720p/1080p、FFmpeg / GStreamer / mpv 与 **Firefox 网页 VP9 硬解端到端验收**

- **改动范围**：若阶段 1/2 已覆盖所有必需内核改动，本阶段可零内核改动（仅在遇到 `vp9_v4l2m2m` / `v4l2vp9dec` / Firefox 兼容边角时打小修补丁，如 `0030`）。
- **Operator 上机验收命令**：
  ```bash
  # 1) Stock Debian ffmpeg vp9_v4l2m2m（720p & 1080p）位精确 framemd5 对比
  for res in 1280x720 1920x1080; do
    ffmpeg -v error -c:v vp9_v4l2m2m -i /tmp/m14-vp9/clip_${res}_vp9.webm -f framemd5 /tmp/hw_${res}.md5
    ffmpeg -v error -c:v vp9         -i /tmp/m14-vp9/clip_${res}_vp9.webm -f framemd5 /tmp/sw_${res}.md5
    diff -u /tmp/sw_${res}.md5 /tmp/hw_${res}.md5 && echo "PASS ffmpeg_vp9_v4l2m2m res=${res} framemd5_diff=0"
  done

  # 2) rpi-ffmpeg (/opt/ffmpeg-venus) vp9_v4l2m2m（与 Firefox 同一库）
  /opt/ffmpeg-venus/bin/ffmpeg -v error -c:v vp9_v4l2m2m -i /tmp/m14-vp9/clip_1280x720_vp9.webm -f null -

  # 3) GStreamer v4l2vp9dec（若 gst-inspect-1.0 v4l2vp9dec 存在）
  gst-launch-1.0 filesrc location=/tmp/m14-vp9/clip_1280x720_vp9.webm ! matroskademux ! vp9parse ! v4l2vp9dec ! \
    video/x-raw,format=NV12 ! checksumsink hash=sha256

  # 4) mpv 硬解验证
  mpv --no-config --vo=null --ao=null --hwdec=v4l2m2m-copy --msg-level=vd=v /tmp/m14-vp9/clip_1280x720_vp9.webm

  # 5) Firefox 端到端 VP9 网页硬解（无手动环境变量，走已烘焙 /usr/bin/firefox-esr 包装）
  #    a) 核实 v4l2test 识别 VP90
  /usr/lib/firefox-esr/v4l2test -d /dev/video1
  #    b) 准备本地 WebM 页面 /tmp/m14-vp9/test-vp9.html（<video autoplay loop muted src="clip_640x360_altref.webm">）
  MOZ_LOG="PlatformDecoderModule:5" firefox-esr file:///tmp/m14-vp9/test-vp9.html 2>&1 | \
    grep -E 'V4L2|vp9_v4l2m2m|DRM PRIME|Got one frame output|IsHardwareAccelerated'
  #    c) 验证 10-bit Profile 2 WebM 在 Firefox 中优雅回退软解（不报错、不崩溃）
  ```
- **期望验收输出（PASS 行格式）**：
  - `PASS ffmpeg_vp9_v4l2m2m res=1280x720 frames=60/60 framemd5_diff=0`
  - `PASS ffmpeg_vp9_v4l2m2m res=1920x1080 frames=60/60 framemd5_diff=0`
  - `PASS gst_v4l2vp9dec res=1280x720 frames=60/60 sha256_match=60/60`（若插件存在）
  - `PASS firefox_vp9_hwdec v4l2test=VP90 codec=vp9_v4l2m2m fmt=DRM_PRIME rdd_fd=/dev/video1 screenshot=ok`
  - `PASS firefox_vp9_p2_fallback sw_decode=ok dmesg_err=0`

---

## 4. 测试素材生成方案与位精确参考校验

设备 rootfs（`backup/m14/20261227-T3/dpkg-installed.txt`）已确认预装 `ffmpeg 7:7.1.6-0+deb13u1`、`libavcodec-extra61`、`libvpx9 1.15.0`（即 `libvpx-vp9` 编码器）、`gstreamer1.0-plugins-{good,bad}`、`mpv 0.40.0` 及 `/opt/ffmpeg-venus`。

### 4.1 测试片生成命令（IVF + WebM 双封装，均在设备或宿主机直接生成）

> **容器说明**：VP9 裸流无 Annex-B 起始码，常规裸帧测试用 **IVF（`-f ivf`）**（32B 文件头 + 每帧 `u32 size` + `u64 pts` + 裸 VP9/superframe payload，解析仅 ~20 行 C 代码）；播放器/浏览器测试用 **WebM（`.webm`）**。

> **Alt-Ref 编码注意**：设备 FFmpeg 7.1.6 的 `libvpx-vp9` 报告 `-auto-alt-ref` 仅支持两遍编码。Stage 2/3 的 alt-ref 素材需先用相同编码参数跑 `-pass 1 -passlogfile <path> -f null /dev/null`，再用 `-pass 2` 写最终 IVF/WebM；单遍运行会生成可解码片段，但不含 alt-ref/superframe，不能作为对应验收素材。

```bash
mkdir -p /tmp/m14-vp9 && cd /tmp/m14-vp9

# 1) 阶段 1：320x256 单帧 Keyframe（Profile 0, 8-bit, 无 alt-ref）
ffmpeg -y -f lavfi -i testsrc2=size=320x256:rate=24:duration=1 \
  -frames:v 1 -pix_fmt yuv420p -c:v libvpx-vp9 -profile:v 0 -b:v 500k -auto-alt-ref 0 \
  -f ivf clip_320x256_kf1.ivf

# 2) 阶段 2a：320x256 多帧 I+P（24 帧 / 2 GOP，无 alt-ref、无 superframe）
ffmpeg -y -f lavfi -i testsrc2=size=320x256:rate=24:duration=1 \
  -frames:v 24 -pix_fmt yuv420p -c:v libvpx-vp9 -profile:v 0 -g 12 -keyint_min 12 \
  -b:v 500k -auto-alt-ref 0 -lag-in-frames 0 \
  -f ivf clip_320x256_ip.ivf

# 3) 阶段 2b：320x256 多层 Alt-Ref + 真 show_existing_frame（60 帧 / 2 GOP；两遍编码）
ffmpeg -y -f lavfi -i testsrc2=size=320x256:rate=30:duration=2 \
  -frames:v 60 -pix_fmt yuv420p -c:v libvpx-vp9 -profile:v 0 -g 30 -keyint_min 30 \
  -b:v 0 -crf 30 -cpu-used 2 -auto-alt-ref 6 -lag-in-frames 25 -pass 1 \
  -passlogfile /tmp/m14-vp9/vp9-320-altref -f null /dev/null
ffmpeg -y -f lavfi -i testsrc2=size=320x256:rate=30:duration=2 \
  -frames:v 60 -pix_fmt yuv420p -c:v libvpx-vp9 -profile:v 0 -g 30 -keyint_min 30 \
  -b:v 0 -crf 30 -cpu-used 2 -auto-alt-ref 6 -lag-in-frames 25 -pass 2 \
  -passlogfile /tmp/m14-vp9/vp9-320-altref \
  -f ivf clip_320x256_altref.ivf

# 4) 阶段 2c：640x360 非 16 倍数高 + 多层 Alt-Ref / SEF（60 帧 / 2 GOP，两遍编码）
ffmpeg -y -f lavfi -i testsrc2=size=640x360:rate=30:duration=2 \
  -frames:v 60 -pix_fmt yuv420p -c:v libvpx-vp9 -profile:v 0 -g 30 -keyint_min 30 \
  -b:v 0 -crf 30 -cpu-used 4 -auto-alt-ref 6 -lag-in-frames 25 -pass 1 \
  -passlogfile /tmp/m14-vp9/vp9-640-altref -f null /dev/null
ffmpeg -y -f lavfi -i testsrc2=size=640x360:rate=30:duration=2 \
  -frames:v 60 -pix_fmt yuv420p -c:v libvpx-vp9 -profile:v 0 -g 30 -keyint_min 30 \
  -b:v 0 -crf 30 -cpu-used 4 -auto-alt-ref 6 -lag-in-frames 25 -pass 2 \
  -passlogfile /tmp/m14-vp9/vp9-640-altref \
  clip_640x360_altref.webm
ffmpeg -y -i clip_640x360_altref.webm -c:v copy -f ivf clip_640x360_altref.ivf

# 5) 阶段 3a：1280x720（720p，60 帧 / 2 GOP，stage=1 边界，WebM）
ffmpeg -y -f lavfi -i testsrc2=size=1280x720:rate=30:duration=2 \
  -frames:v 60 -pix_fmt yuv420p -c:v libvpx-vp9 -profile:v 0 -g 30 -keyint_min 30 \
  -b:v 2M -auto-alt-ref 1 -lag-in-frames 25 -pass 1 \
  -passlogfile /tmp/m14-vp9/vp9-720p -f null /dev/null
ffmpeg -y -f lavfi -i testsrc2=size=1280x720:rate=30:duration=2 \
  -frames:v 60 -pix_fmt yuv420p -c:v libvpx-vp9 -profile:v 0 -g 30 -keyint_min 30 \
  -b:v 2M -auto-alt-ref 1 -lag-in-frames 25 -pass 2 \
  -passlogfile /tmp/m14-vp9/vp9-720p \
  clip_1280x720_vp9.webm

# 6) 阶段 3b：1920x1080（1080p，60 帧 / 2 GOP，stage=2 + 最大 8160 MB 上限，WebM）
ffmpeg -y -f lavfi -i testsrc2=size=1920x1080:rate=30:duration=2 \
  -frames:v 60 -pix_fmt yuv420p -c:v libvpx-vp9 -profile:v 0 -g 30 -keyint_min 30 \
  -b:v 4M -auto-alt-ref 1 -lag-in-frames 25 -pass 1 \
  -passlogfile /tmp/m14-vp9/vp9-1080p -f null /dev/null
ffmpeg -y -f lavfi -i testsrc2=size=1920x1080:rate=30:duration=2 \
  -frames:v 60 -pix_fmt yuv420p -c:v libvpx-vp9 -profile:v 0 -g 30 -keyint_min 30 \
  -b:v 4M -auto-alt-ref 1 -lag-in-frames 25 -pass 2 \
  -passlogfile /tmp/m14-vp9/vp9-1080p \
  clip_1920x1080_vp9.webm

# 7) 负向验证片：320x256 VP9 Profile 2（10-bit，必须被控件与 PSC 拒绝且不挂死）
ffmpeg -y -f lavfi -i testsrc2=size=320x256:rate=24:duration=1 \
  -frames:v 8 -pix_fmt yuv420p10le -c:v libvpx-vp9 -profile:v 2 -g 8 \
  -b:v 500k -auto-alt-ref 0 \
  clip_320x256_p2_10bit.webm
ffmpeg -y -i clip_320x256_p2_10bit.webm -c:v copy -f ivf clip_320x256_p2_10bit.ivf
```

> **提取单帧 raw VP9 的快捷方法**：对上述 `.ivf`，只需跳过前 32 字节文件头，按小端读 `u32 frame_size`（再跳过 8 字节 `pts`）即可取得严格逐帧裸 payload（`tools/m14-venus-vp9.c` 直接内建该 15 行 IVF 读取器，无需外部拆包）。

### 4.2 位精确参考 NV12 生成与校验

```bash
for f in clip_320x256_kf1 clip_320x256_ip clip_320x256_altref clip_640x360_altref; do
  ffmpeg -y -c:v vp9 -i "${f}.ivf" -pix_fmt nv12 -f rawvideo "${f}.ref.nv12"
done

# `auto-alt-ref 6` streams must contain real one-byte show_existing_frame subframes.
# The extra Annex-B packer makes a synthetic 2-visible-subframe superframe so one ETB
# can exercise multiple FBDs; this is a driver/firmware probe, not a normal WebM packet.
./venus-vp9 --inspect-only clip_320x256_altref.ivf --require-sef
python3 /tmp/m14-t5/m14-vp9-pack-superframe.py \
  clip_320x256_altref.ivf clip_320x256_multi_fbd.ivf
./venus-vp9 --inspect-only clip_320x256_multi_fbd.ivf --require-sef --require-multi-shown
./venus-vp9 /dev/video1 clip_320x256_multi_fbd.ivf clip_320x256_altref.ref.nv12 \
  320 256 --passes 1 --require-sef --require-multi-shown
```

- 裸测工具 `venus-vp9` 沿用 `m14-venus-multiframe.c` 逻辑：对 CAPTURE NV12（`bytesperline = ALIGN(W, 128)`、`scanlines = ALIGN(H, 32)`、UV 偏移 `bytesperline * scanlines`）按 `crop.width × crop.height` 去 padding 后计算逐帧 SHA-256，与 `.ref.nv12` 逐帧比对（VP9 规范同样为完全确定性整数反变换与环路滤波，8-bit 硬解与 `ffmpeg -c:v vp9` 软解**必须 100% bit-exact**）。
- FFmpeg 级校验直接比对 `ffmpeg -c:v vp9_v4l2m2m ... -f framemd5` 与 `ffmpeg -c:v vp9 ... -f framemd5`（要求 `diff` 为 0 行）。

---

## 5. 风险、未决点与 Operator 上机只读实验清单

### 5.1 风险与未决点

| 编号 | 风险 / 未决点 | 影响 | 应对 / 验证手段 |
|---|---|---|---|
| **R1** | **Ravelin 2.6 对 VP9 内部缓冲集合与黄金尺寸的实际校验**（是否如 Iris 一样仅需 `PERSIST + BIN + LINE`，不需要 `COMV / NON_COMV`） | 若固件意外要求 `BUF_NON_COMV` 或更大 `PERSIST/LINE`，阶段 1 `START` 会返回错误 | 实验 E1 开启 `trace_probe=1` 抓 `T2r5` 与 `FWDBG`（`Total Internal Persist/Bin/Scratch Buffer size requested`）日志直接核实 |
| **R2** | **VP9 `BUF_DPB` 数量（9 vs 11）与 alt-ref 动态上调**（`venus.mbn` `0x10e9f0` `"FW min output count increased to Max(11)"`） | 若首帧 PSC 返回 `9` 而后续 alt-ref 帧需要 `11`，可能导致 DPB 不足或触发二次 PSC | 实验 E1/E2 观察首次 PSC 的 `min=%u` 以及 alt-ref 流中是否出现二次 PSC；必要时直接按 `max(dec->count, 11)` 分配 `BUF_DPB` |
| **R3** | **非 16 倍数尺寸（`640×360`、`854×480`）的 PSC `coded` 与 `crop` 上报语义** | 若固件回报的 `coded` 与 `setup_raw` / `settings_change` 上界不匹配会报 `-EINVAL` / `-ERANGE` | 实验 E2 用 `640×360` 实测 `T2r5 PSC` 与 `setup_raw` |
| **R4** | **Superframe 批量回包时序与 `PROP_PICTURE` 绑定** | 若单次 `ETB` 含 superframe 且驱动假设 1:1 `ETB:FBD` 会卡死（内核已解耦，但测试工具需异步收发，不要写死 1 发 1 收） | `venus-vp9` 使用 `poll()` 独立驱动 OUTPUT/CAPTURE；阶段 2 已用 Annex-B 双可见子帧合成流验证单 ETB → 多 FBD，日志见 `20261228-1125-t5-vp9-s2-sef-supplement.txt` |
| **R5** | **Firefox + YouTube 10-bit Profile 2 HDR 误进硬解** | 若 `vdec_ctrls.c` 仍放行 `VP9_PROFILE_2`，`rpi-ffmpeg` `check_profile()` 会放行 10-bit 流导致失败后二次回退 | **阶段 1 即收紧 `vdec_ctrls.c` Gen2 下仅暴露 `VP9_PROFILE_0`** + `settings_change()` 纵深拦截 `bit_depth != BIT_DEPTH_8`（实验 E3） |
| **R6** | **同流动态换分辨率（VP9 DRC，如 YouTube 自适应码率切分辨率）** | 当前 `settings_change()` 拒绝第二次 PSC（`dec->changed == true -> -ERANGE`），触发错误后 Firefox 会回退软解或重建解码器 | 本轮明确先支持固定分辨率（含 `rpi-ffmpeg-sky-dims.patch` 初始尺寸）；VP9 流内 DRC + `S_FMT(0x0)` 放宽留作后续独立补丁 |
| **R7** | **`gstreamer1.0-plugins-good` 的 `v4l2vp9dec` 可用性** | 依赖内核放行 `V4L2_PIX_FMT_VP9` 后 GStreamer 动态探测注册，且 Debian 1.26 插件对 `v4l2vp9dec` 支持度待确认 | 实验 E0（当前）与阶段 1 后分别 `gst-inspect-1.0 v4l2vp9dec` 核实；Firefox 走 `rpi-ffmpeg` `vp9_v4l2m2m`，不依赖 GStreamer |

### 5.2 需要 Operator 在设备上执行的只读实验清单

> **E0 在当前内核（不改任何驱动）即可立即执行**；E1–E4 在对应阶段上机时配合只读观察/抓日志执行。

| 编号 | 目的 | 执行命令（设备上） | 期望观察到的输出 |
|---|---|---|---|
| **E0** | **（现在即可跑，纯只读）**确认机载 `libvpx-vp9` 编码器、系统与 `/opt/ffmpeg-venus` 的 `vp9_v4l2m2m`、GStreamer `vp9parse`/`v4l2vp9dec` 及当前 `v4l2test` 输出 | ```bash
ffmpeg -hide_banner -encoders | grep -i vp9
ffmpeg -hide_banner -decoders | grep -i vp9
/opt/ffmpeg-venus/bin/ffmpeg -hide_banner -decoders | grep -i vp9
gst-inspect-1.0 vp9parse | head -n 5
gst-inspect-1.0 v4l2vp9dec 2>&1 | head -n 5
/usr/lib/firefox-esr/v4l2test -d /dev/video1
``` | 1) 系统 `ffmpeg` 含 `libvpx-vp9` 与 `vp9_v4l2m2m`；<br>2) `/opt/ffmpeg-venus/bin/ffmpeg` 含 `vp9_v4l2m2m`；<br>3) `vp9parse` 存在；`v4l2vp9dec` 当前未注册（驱动未放行 VP9）；<br>4) `v4l2test` 当前输出 `V4L2_OUTPUT_FMTS: H264`（阶段 1 放行后应出现 `VP90`）。 |
| **E1** | **（阶段 1 首测）**验证 `PROP_CODEC=5`、`change_vp9[]`（6 项）、3 项内部缓冲（`PERSIST+BIN+LINE`，无 `COMV`/`NON_COMV`）被固件接受，并抓取 `FWDBG` 黄金尺寸与 PSC 返回的 `min` DPB 数 | ```bash
echo 1 | sudo tee /sys/module/venus_core/parameters/trace_probe
sudo dmesg -C
./venus-vp9 /dev/video1 /tmp/m14-vp9/clip_320x256_kf1.ivf /tmp/m14-vp9/clip_320x256_kf1.ref.nv12 320 256 --frames 1 --passes 1
dmesg | grep -E 'T2r|FWDBG|venus|VP9|vpx|HFI_BUFFER'
``` | 1) 无 `Error in HFI_PROP_CODEC` / `Unsupported prop` / `insufficient memory`；<br>2) 见 `T2r5 OPEN ... VP9` → `T2r5 PSC ... coded=320x256 min=9(或11) prof=0 bd=0x80008`；<br>3) 如有 `FWDBG` 尺寸日志，驱动值均 `>= FW golden size`；<br>4) 单帧 SHA-256 100% 匹配。 |
| **E2** | **（阶段 1/2 对齐与 Superframe 核查）**确认 `640×360` 非 16 倍数高在 PSC 的 `coded`/`crop` 对齐行为，以及 `-auto-alt-ref 1` Superframe 流中固件是否正常拆解且无二次 PSC 失败 | ```bash
echo 1 | sudo tee /sys/module/venus_core/parameters/trace_probe
sudo dmesg -C
./venus-vp9 /dev/video1 /tmp/m14-vp9/clip_640x360_altref.ivf /tmp/m14-vp9/clip_640x360_altref.ref.nv12 640 360 --passes 1
dmesg | grep -E 'T2r5 (OPEN|PSC|DPB)|SUPER_FRAME|setup_raw|out of range|error'
``` | 1) 记录 `coded` 为 `640x360` 还是 `640x368`，`setup_raw` 无 mismatch；<br>2) 60/60 帧 SHA-256 全匹配、PTS 单调、无 `Need bigger yuv buffer pool` 或第二次 PSC `-ERANGE`。 |
| **E3** | **（阶段 2/3 Profile 2 拒绝与 Firefox 探测验证）**验证 `vdec_ctrls.c` 仅暴露 `VP9_PROFILE_0` 时：`rpi-ffmpeg` 与 Firefox 对 Profile 2 10-bit 直接回退软解、裸喂 Profile 2 被 PSC 干净拒绝且不影响后续会话 | ```bash
v4l2-ctl -d /dev/video1 --list-ctrls-menus | grep -A 6 -i vp9
./venus-vp9 /dev/video1 /tmp/m14-vp9/clip_320x256_p2_10bit.ivf /dev/null 320 256 --frames 2 --passes 1; echo "raw_rc=$?"
/opt/ffmpeg-venus/bin/ffmpeg -v verbose -c:v vp9_v4l2m2m -i /tmp/m14-vp9/clip_320x256_p2_10bit.webm -f null - 2>&1 | grep -iE 'profile|error|v4l2'
./venus-vp9 /dev/video1 /tmp/m14-vp9/clip_320x256_ip.ivf /tmp/m14-vp9/clip_320x256_ip.ref.nv12 320 256 --passes 1
``` | 1) `vp9_profile` 菜单仅含 `0: 0`；<br>2) 裸喂 Profile 2 返回非零且 `dmesg` 仅见 `bit_depth/profile` 拒绝、无 `SYS_ERROR`；<br>3) `rpi-ffmpeg` `check_profile()` 拒绝 `profile=2`；<br>4) 紧随的 Profile 0 解码正常 PASS。 |
| **E4** | **（阶段 3 Firefox 端到端观测）**确认 Firefox RDD 对本地 WebM 走 `/dev/video1` `vp9_v4l2m2m` + `DRM_PRIME`，核对 RDD 进程 CPU 与画面截图 | ```bash
/usr/lib/firefox-esr/v4l2test -d /dev/video1
MOZ_LOG="PlatformDecoderModule:5" firefox-esr file:///tmp/m14-vp9/test-vp9.html 2>&1 | grep -E 'V4L2|vp9|DRM PRIME|Got one frame'
ls -l /proc/$(pgrep -f 'tab|rdd' | head -n 5)/fd 2>/dev/null | grep video1
``` | 1) `v4l2test` 见 `VP90`；<br>2) Firefox 日志见 `V4L2 codec vp9_v4l2m2m`、`Requesting pixel format DRM PRIME`、`V4L2 Got one frame output`；<br>3) RDD 打开 `/dev/video1`，画面无花屏/绿边，CPU 显著低于软解。 |
