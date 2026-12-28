# M14-T4：SM4450 / AR50-Lite HEVC 8-bit 硬件解码设计方案

> **文档状态**：设计完成（只读调研，未改动内核/补丁/固件/设备）  
> **适用范围**：Redmi 12 5G（`sky`，SM4450 / AR50-Lite），固件 `firmware/qcom/venus-7.0/venus.mbn`（`video-firmware.2.6-466e8c…`，1,860,200 B），基于已验收的 H.264 8-bit HFI Gen2 解码后端（补丁 `0018..0027`）。  
> **严格边界**：**仅覆盖 HEVC 8-bit（Main / Main Still Picture profile，4:2:0，线性 NV12 输出）硬件解码**；不包含 VP9、AV1（固件无实现）、10-bit（Main10 / P010 / TP10）及编码。

---

## 1. 固件与 HFI Gen2 协议事实核查（只读证据）

### 1.1 固件能力与 `codecs=5 / dec=0x6002 / enc=0x2002` 来源核对

1. **固件内含完整 HEVC 解码实现（`venus.mbn` 静态核查）**  
   对 `firmware/qcom/venus-7.0/venus.mbn`（1,860,200 B，12,965 条 ASCII 字符串）扫描确认：
   - **源文件模块**：`vfw_h265_decoder.c`、`vfw_h265_dpb.c`、`vfw_h265_main.c`、`vfw_h265_paraset.c`、`vfw_h265_ref_list.c`、`vfw_h265_ref_mark.c`、`vfw_h265_sli_hdr.c`、`vfw_swi_h265d.c`（以及 `265d` 标识）。
   - **入口与流水线函数**（偏移 `0x10ab94..0x10bd24`）：`h265Dec_Initialize`、`h265Dec_LoadResources`、`h265Dec_Start`、`h265Dec_Continue`、`h265Dec_Destroy`、`h265Dec_Resume_c2`、`h265Dec_SetIntProperty_c2`、`h265Dec_VspDriver`、`h265Dec_VppDriverCore`、`h265DecProcessNAL`、`h265DecSendIPSC`、`h265DecSendOPSC`、`h265DecPopulateDPBList`、`h265VspParseVps`、`ox_h265VspParseSps`、`ox_h265VspParsePps`、`h265VspParseSliceHdr`、`h265DpbPopOnePic`、`VENUS_VPP_FE_SAO_*`。
   - **编码器/其他编解码器核对**：同固件还含 H.264（`vfw_h264_*`）、VP9（`vpx_decoder.c`）与 HEVC 编码（`venus_venc_codec_h265.c`）；**AV1 为 0 处匹配**。

2. **probe 上报 `codecs=5, dec=0x6002, enc=0x2002` 的准确来源**  
   日志 `docs/m14-video/logs/20261227-1740-venus-gen2-probe.txt` 中的 `codecs=5 dec=0x6002 enc=0x2002` 并非固件动态下发，而是 `venus_gen2_process_queue()`（`drivers/media/platform/qcom/venus/hfi_venus.c:1434`）在 `SYS_INIT` 成功后调用 `hfi_platform_parser(core, NULL)`，由 **`drivers/media/platform/qcom/venus/hfi_platform_v4.c:249-393`** 的 `caps_lite[]`（匹配 `VPU_VERSION_AR50_LITE` + `HFI_VERSION_4XX`）静态填充：
   - 解码位掩码：`HFI_VIDEO_CODEC_H264 (0x2) | HFI_VIDEO_CODEC_HEVC (0x2000) | HFI_VIDEO_CODEC_VP9 (0x4000) = 0x6002`（3 项）；
   - 编码位掩码：`HFI_VIDEO_CODEC_H264 (0x2) | HFI_VIDEO_CODEC_HEVC (0x2000) = 0x2002`（2 项）；合计 `codecs=5`。
   - `caps_lite[1]`（`HFI_VIDEO_CODEC_HEVC`, `VIDC_SESSION_TYPE_DEC`, `hfi_platform_v4.c:273-291`）声明的能力上限：
     | 能力项 | 范围 / 上限 | 说明 |
     |---|---|---|
     | `FRAME_WIDTH` / `FRAME_HEIGHT` | `128 .. 1920`（step 2） | **最大 1080p，不支持 4K** |
     | `MBS_PER_FRAME` | `64 .. 8160` | `1920 × 1088 / 256 = 8160`，与 `hfi_gen2_dec.c:296` 校验一致 |
     | `MBS_PER_SECOND` | `64 .. 244800` | 对应 1080p@30（`sm4450_res.max_load = 352800` 约 1080p@43–60） |
     | `BITRATE` / `FRAMERATE` | `<= 60 Mbps` / `<= 120 fps` | `MAX_VIDEOCORES = 1`（单核单 pipe） |
     | 频率表 `codec_freq_data_lite` | `{ V4L2_PIX_FMT_HEVC, DEC, 440, 0, 440 }` | `hfi_platform_v4.c:408` **已预置** |

3. **固件对 HEVC 的限制与约束线索（来自 `venus.mbn` 字符串表）**
   - **SKU / Fuse 门控检查**：`0x10b0d8` 存在 `"%s(%d): HEVC is not supported in this core."`（紧邻 `h265Dec_Destroy` / `h265Dec_Initialize`）。这是高通共享 Venus 7.0 固件对低端裁剪核的运行时 fuse 保护（SM4450 / Snapdragon 4 Gen 2 官方规格支持 1080p HEVC 硬解，但**必须通过只读/Phase 1 上机验证确认不会被 fuse 拒绝**，见 §5 实验 E1）。
   - **仅支持 8-bit 线性 NV12 与 4:2:0**：
     - `"%s(%d): DX 10 bit linear not supported"`、`"%s(%d): Unsupported configuration: bit_depth_luma = %u, bit_depth_chroma = %u, pic_width = %u, pic_height = %u"`（`0x10a7ac`）；
     - `"422/444 not supported"`（仅 4:2:0）；
     - 因此本设计严格只允许 8-bit（`HFI_PROP_LUMA_CHROMA_BIT_DEPTH == 0x00080008`），在 PSC 阶段收到 10-bit 码流时明确返回 `-EOPNOTSUPP` 拒绝，避免固件异常或花屏。
   - **分辨率对齐约束**：
     - `"%s(%d): HostDriver: Width[%d]/height[%d] which are non multiples of 8 is not supported !"`；
     - `"%s(%d): Invalid Bitstream Resolution: Width or Height has to be aligned to %d"`。
     - 注：HEVC 规范允许 SPS 编码宽高为 8 的倍数（如 `640×360`，其中 `360 % 16 == 8`），不必像 H.264 那样强行补到 16 倍数（`640×368 + bottom_crop=8`）。见 §1.4 与实验 E2。
   - **Tiles / WPP**：固件内含 `tile_offset_manager`、`"Pic %d Slice %d New tile_offset addr 0x%x"`、`"Release hw_pic 0x%x tile_offset addr 0x%x"`，配合正确尺寸的 `BUF_PERSIST`（含 `H265_NUM_TILE * 4`）与 `BUF_NON_COMV` 即可支持普通单 tile / 多 tile 码流。
   - **Profile / Level 错误提示**：`0x114568` `"Unsupported H265 profile %d"`、`0x1145b0` `"Unsupported H265 level %d"`、`"Slice error type H265_SPS_UNSUPPORTED_PROFILE"`。
   - **内建 Scratch 尺寸核对日志（极有用的调试锚点）**：`0x117d64..0x118040` 包含 `"HFI_BUFFER_COMMON_INTERNAL_SCRATCH_1_{LINE,NON_COMV,COMV}, Driver macro size = %d vs FW HFI macro size = %d vs FW golden buffer size = %d"`，在 `trace_probe=1` 开启固件 debug log 后可直接比对驱动分配值与固件黄金尺寸。

---

### 1.2 Ravelin HFI Gen2 HEVC 协议与 `PROP_*` 交叉核对

通过交叉比对（1）`venus.mbn` 的 32-bit 小端（LE）常量扫描与字符串表（`0x108c24..0x108dd0`、`0x11521c..0x115350`）、（2）主线 `drivers/media/platform/qcom/iris/iris_hfi_gen2_{defines.h,c,command.c,response.c}`、（3）`dragon-q6a` 参考及（4）现有 `venus/hfi_gen2_dec.c`（H.264 已跑通）：

#### A. Codec ID（`HFI_PROP_CODEC = 0x03000100`, `PAY_ENUM = 9`）

| 符号 | 值 | 依据 |
|---|---|---|
| `HFI_CODEC_DECODE_AVC` | **`1`** | `iris_hfi_gen2_defines.h:191`，现有 `hfi_gen2_dec.c:316` 已上机验证 |
| `HFI_CODEC_ENCODE_AVC` | `2` | `iris_hfi_gen2_defines.h:192` |
| **`HFI_CODEC_DECODE_HEVC`** | **`3`** | `iris_hfi_gen2_defines.h:193` + `iris_hfi_gen2_command.c:760`（Ravelin 2.6 与 SM8550/VPU2 共享同一 HFI Gen2 enum 空间；`venus.mbn` 有 5 处 `0x03000100` LE 引用及 `"Error in HFI_PROP_CODEC"` @ `0x1115dc`） |
| `HFI_CODEC_ENCODE_HEVC` | `4` | `iris_hfi_gen2_defines.h:194` |
| `HFI_CODEC_DECODE_VP9` | `5` | `iris_hfi_gen2_defines.h:195`（不在本轮范围） |

> **注意区分两套常量**：`venus` 内部 `hfi_helper.h:247` 的 legacy 掩码 `HFI_VIDEO_CODEC_HEVC = 0x2000`（由 `hfi.c:43` `to_codec_type(V4L2_PIX_FMT_HEVC)` 返回，用于 `caps_lite` 与 `inst->hfi_codec`），必须在 `venus_gen2_dec_open()` 中映射为 HFI Gen2 枚举值 **`3`** 再通过 `PROP_CODEC` 发送给固件。

#### B. 会话属性 `PROP_*` 全量核对表（H.264 已有 vs HEVC 新增/省略）

| 宏名（`hfi_gen2_dec.c` / `iris`） | ID | `venus.mbn` 证据（LE 命中 / 字符串） | H.264 状态 | HEVC 8-bit 行为与载荷 |
|---|---|---|---|---|
| `PROP_CODEC` | `0x03000100` | 5 次 LE / `0x1115dc` | 已用 (`1`) | **改为 `3`** (`PAY_ENUM`, port `0`) |
| `PROP_COLOR` | `0x03000101` | 2 次 LE / `0x1152b4` | 已用 (`1`=NV12) | **复用 (`1`=NV12)** (`PAY_U32`, `PORT_RAW`) |
| `PROP_SECURE` | `0x03000102` | 3 次 LE / `HFI_PROP_SECURE` | 已用 (`0`) | **复用 (`0`)** (`PAY_U32`, port `0`) |
| `PROP_RESOLUTION` | `0x03000103` | 3 次 LE / `0x108c24` | 已用 | **复用** (`w<<16 \| h`, `PAY_U32`, 双端口 + PSC 订阅) |
| `PROP_STRIDE` | `0x03000104` | 2 次 LE / `0x1152cc` | 已用 | **复用** (`{ALIGN(w,128)<<16\|ALIGN(h,32), stride<<16\|lines/2}`, `PAY_U64`, `PORT_RAW`) |
| `PROP_CROP` | `0x03000105` | 3 次 LE / `0x108c50` | 已用 | **复用** (`PAY_PACK64`; `PORT_BS` 初值 `{0x10001, 0x10001}` 强制首次 PSC) |
| `PROP_PROFILE` | `0x03000107` | 4 次 LE / `0x108c74` | 已用 (`0`) | **复用（值域为 HEVC V4L2 enum）**：初值 `0` (`V4L2_MPEG_VIDEO_HEVC_PROFILE_MAIN`)，`PORT_BS` 用 `PAY_ENUM`，`PORT_RAW` 用 `PAY_U32` |
| `PROP_LEVEL` | `0x03000108` | 4 次 LE / `0x108c90` | 已用 (`11`=L4.0) | **复用（值域为 HEVC V4L2 enum）**：初值 `7` (`V4L2_MPEG_VIDEO_HEVC_LEVEL_5`，与 `iris_hfi_gen2.c:92` 一致；Level 4.0=`5`、4.1=`6`、5.0=`7`) |
| **`PROP_TIER`** *(新增)* | **`0x03000109`** | **4 次 LE / `0x108cac` `HFI_PROP_TIER %x port %d`** | 未使用 | **HEVC 必需**（`iris_hfi_gen2.c:1806`）：初值 `0` (`V4L2_MPEG_VIDEO_HEVC_TIER_MAIN`) 或 `1` (`HIGH`，`iris_hfi_gen2.c:121`)；`PORT_BS` 用 `PAY_ENUM`，`PORT_RAW` 用 `PAY_U32`；加入 HEVC PSC 订阅列表并回读 |
| `PROP_STAGE` | `0x0300010a` | 3 次 LE / `0x11521c` | 已用 (`1`/`2`) | **复用**：`w*h <= 1280*720 ? 1 : 2`（720p 以下 stage 1，1080p stage 2） |
| **`PROP_BIT_DEPTH`** *(新增)* | **`0x0300010f`** | **1 次 LE / `0x108cc8` `HFI_PROP_LUMA_CHROMA_BIT_DEPTH %x port %d`** | 未使用 | **HEVC 必需**（`iris_hfi_gen2.c:1802`）：初值 `0x00080008` (`(8<<16)\|8`, `PAY_U32`, 双端口)；加入 HEVC PSC 订阅列表，PSC 回包校验 `bit_depth == 0x00080008`，否则返回 `-EOPNOTSUPP` 拒绝 10-bit |
| `PROP_CODED` | `0x03000120` | 2 次 LE / `0x108d84` + `0x10ac00` | 已用 (`1`) | **HEVC 省略**：`iris_hfi_gen2.c:1799` 的 `sm8550_vdec_input_config_param_hevc[]` 不含此项；`venus.mbn` `vfw_h265_decoder.c` (`0x10ac00`) 会打印 `"HFI_PROP_CODED_FRAMES not 1, ignore"` |
| `PROP_MAX_COUNT` | `0x03000123` | 2 次 LE / `HFI_PROP_BUFFER_HOST_MAX_COUNT` | 已用 (`32`) | **复用** (`VIDEO_MAX_FRAME = 32`) |
| `PROP_MIN_COUNT` | `0x03000124` | 1 次 LE / `0x108cf4` | 已用 (`4`→PSC) | **复用**（初值 `4`，PSC 返回固件 DPB 最小输出数） |
| `PROP_POC` | `0x03000128` | 1 次 LE / `0x108da8` + `0x10ac2c` | 已用 (`0`) | **HEVC 省略**：`sm8550_vdec_input_config_param_hevc[]` 不含此项；`venus.mbn` `vfw_h265_decoder.c` (`0x10ac2c`) 会打印 `"HFI_PROP_PIC_ORDER_CNT_TYPE not 0, ignore"` |
| `PROP_SIGNAL` | `0x03000155` | 3 次 LE / `0x108dd0` | 已用 | **复用**（`PORT_BS` 用 `PAY_PACK32`，`PORT_RAW` 用 `PAY_U32`） |
| `PROP_ORDER` | `0x0300015b` | 字符串 `HFI_PROP_DECODE_ORDER_OUTPUT` | 已用 (`0`) | **复用 (`0`)**：按显示顺序输出（自动完成 B 帧 POC 重排） |
| `PROP_PICTURE` | `0x03000162` | 3 次 LE / 输出属性订阅 | 已用 | **复用**：`hfi_gen2_dec.c:657` **已映射 `PIC_IDR(0x1) \| PIC_I(0x8) \| PIC_CRA(0x10) \| PIC_BLA(0x20)` → `V4L2_BUF_FLAG_KEYFRAME`**！ |
| `PROP_DEFAULT_HEADER` | `0x03000168` | 字符串 `HFI_PROP_DEC_DEFAULT_HEADER` | 已用 (`0`) | **复用 (`0`)** |
| `PROP_NO_OUTPUT` | `0x0300016a` | 2 次 LE / 输入属性订阅 | 已用 | **复用** |
| `PROP_SUBFRAME` | `0x03000183` | 1 次 LE / 输入属性订阅 | 已用 | **复用** |
| ~~`PROP_OPB_ENABLE`~~ | `0x03000184` | **0 次 LE / 0 条字符串** | 未使用 | **不要发送**（Iris VPU3x 特性，Ravelin 2.6 无此属性） |
| ~~`PROP_COMV_BUFFER_COUNT`~~ | `0x03000193` | **0 次 LE / 0 条字符串** | 未使用 | **不要发送**（Iris VPU3x 特性，Ravelin 2.6 无此属性） |

> **关键发现**：`venus.mbn` 中 `0x108c24..0x108dd0` 连续出现的 PSC 属性打印表顺序与 `iris_hfi_gen2.c:1799-1808` 的 `sm8550_vdec_input_config_param_hevc[]` 完全吻合：
> `BITSTREAM_RESOLUTION`、`CROP_OFFSETS`、`LUMA_CHROMA_BIT_DEPTH`、`BUFFER_FW_MIN_OUTPUT_COUNT`、`PROFILE`、`LEVEL`、`TIER`、`SIGNAL_COLOR_INFO`（共 8 项）。

---

### 1.3 HEVC 内部缓冲区（Internal Buffers）尺寸公式（关键差异，不可复用 H.264 公式）

HEVC 使用 64×64 CTU（LCU）、SAO 滤波与不同的 CABAC/Colocated-MV 结构，5 个内部缓冲区均与 H.264 不同。以下公式直接核自 `drivers/media/platform/qcom/iris/iris_vpu_buffer.{h,c}`，并与 `drivers/media/platform/qcom/venus/hfi_plat_bufs_v6.c` 交叉核对（AR50-Lite 为 `num_vpp_pipes = 1`，`is_opb = true` 因输出为线性 NV12 + 内部 UBWC DPB）：

1. **`BUF_PERSIST`（type `12`，port `0`）**
   - H.264 现值：`288 * 512 = 147,456 B`（`hfi_gen2_dec.c:336`）。
   - **HEVC 公式**（`iris_vpu_buffer.c:188` `hfi_buffer_persist_h265d(0)`）：
     ```c
     ALIGN(1024 * 100 + 48 * 3072 + (128 * 32 + 1) * 4 + 32 * 4096, 256)
     = ALIGN(102400 + 147456 + 16388 + 131072, 256)
     = 397,312 B (~388 KiB)
     ```
     对比：`hfi_plat_bufs_v6.c:1021` 为 `249,856 B`（未含 `H265_NUM_FRM_INFO * H265_DISPLAY_BUF_SIZE = 147,456 B`）；使用 `397,312 B` 严格覆盖两者且包含 tile offset 与 SEI 空间。

2. **`BUF_BIN`（type `7`，`PORT_BS`）**
   - **HEVC 公式**（`iris_vpu_buffer.c:78-112` `hfi_buffer_bin_h265d`，`num_vpp_pipes = 1`）：
     ```c
     u32 aw = ALIGN(w, 16), ah = ALIGN(h, 16);
     u32 product = aw * ah;
     u32 size_yuv = (product <= 1280 * 736) ? (1280 * 736 * 3 / 2) : (product * 3 / 2);
     u32 bin = ALIGN(size_yuv * 2, 256) + ALIGN(size_yuv * 2, 256); /* HDR ratio=2, RES ratio=2 */
     ```
     *注*：对比 H.264 现实现 `w*h*1152`（`320×256` 仅 368 KiB），HEVC 有 `BIN_BUFFER_THRESHOLD = 1280×736` 下限，≤720p 统一为 **5,652,480 B (~5.39 MiB)**；若沿用 H.264 公式会在 `h265Dec_LoadResources` 触发 `"Attach fail reason %d, insufficient memory"`。

3. **`BUF_COMV`（type `10`，`PORT_BS`）**
   - **HEVC 公式**（`iris_vpu_buffer.c:138-147` `hfi_buffer_comv_h265d`，与 `hfi_plat_bufs_v6.c:576` 完全一致）：
     ```c
     u32 mb_w = DIV_ROUND_UP(w, 16), mb_h = DIV_ROUND_UP(h, 16);
     u32 per_buf = ALIGN((mb_w * mb_h) << 8, 512); /* 256 B/MB，约为 H.264 的 1.85 倍 */
     u32 comv = per_buf * comv_count + 512;        /* 初始 comv_count = MAX_DPB (18) */
     ```

4. **`BUF_NON_COMV`（type `11`，`PORT_BS`）**
   - **HEVC 公式**（`iris_vpu_buffer.c:177-186, 258-286` `hfi_buffer_non_comv_h265d`）：
     ```c
     u32 lcu = (ALIGN(w, 64) / 16) * (ALIGN(h, 64) / 16);
     u32 n   = min_t(u32, ALIGN(lcu * 32, 256), 3601); /* H265D_MAX_SLICE + 1 */
     u32 bse = 2 * n * 64;                             /* SIZE_H265D_BSE_CMD_PER_BUF = 64 */
     u32 vpp = min_t(u32, 2 * ALIGN(n, 4) * 256, SZ_1M);
     u32 non_comv = ALIGN(bse, 256) + ALIGN(vpp, 256) +
                    ALIGN(32 * 20 * 22 * 4, 256) +     /* 56,320 B */
                    ALIGN(4 * lcu, 256) +
                    ALIGN(32 * 2048, 256) +            /* SIZE_HW_PIC(SIZE_H265D_HW_PIC_T) */
                    4096;                              /* HDR10_HIST_EXTRADATA_SIZE */
     ```

5. **`BUF_LINE`（type `8`，`PORT_BS`）**
   - **HEVC 公式**（`iris_vpu_buffer.c:288-405` `hfi_buffer_line_h265d`, `is_opb = true`, `num_vpp_pipes = 1`）：
     ```c
     u32 se_left = max3((h + 15) / 8 * 16, (h + 31) / 8 * 16, (h + 63) / 8 * 16);
     u32 top_luma = max_t(u32, ALIGN(ALIGN(w, 32) / 32 * 256, 256) + 31 * 256, 32 * ALIGN(h, 8));
     u32 llb = ALIGN((ALIGN(h, 8) / 2) * 64, 32);
     u32 vpss_lb = top_luma * 2 + llb * 2;
     u32 line = ALIGN(640 * (ALIGN(w, 64) + 8) * 2, 256) +
                ALIGN(64 * (ALIGN(w, 64) / 16), 256) +
                ALIGN(64 * (ALIGN(h, 64) / 16), 256) +
                ALIGN(se_left, 256) +
                ALIGN(128 * DIV_ROUND_UP(w, 16), 256) +
                ALIGN(384 * DIV_ROUND_UP(w, 16), 256) +
                ALIGN(DIV_ROUND_UP(w, 64) * 128, 256) +
                ALIGN(DIV_ROUND_UP(h, 64) * 128, 256) +
                ALIGN(ALIGN(h, 16) * 32, 256) * 4 +
                ALIGN(DIV_ROUND_UP(w, 64) * DIV_ROUND_UP(h, 64) * 128, 256) +
                vpss_lb;
     line = ALIGN(line, 256);
     ```

6. **`BUF_DPB`（type `6`，`PORT_RAW`）**
   - **与 H.264 8-bit 完全相同**：`dec->count` 个，每个 `2 * venus_helper_get_framesz_raw(HFI_COLOR_FORMAT_NV12_UBWC, dec->width, dec->height)`（`hfi_gen2_dec.c:403`）。

#### 典型分辨率下的 HEVC 8-bit 内部缓冲总内存速算表（`MAX_DPB = 18`）

| 分辨率 | `BUF_PERSIST` | `BUF_BIN` | `BUF_COMV` (`×18`) | `BUF_NON_COMV` | `BUF_LINE` | 5 项合计 |
|---|---|---|---|---|---|---|
| `320×256` | 388 KiB | 5.39 MiB | 1.41 MiB | 1.48 MiB | 0.48 MiB | **~9.1 MiB** |
| `640×368` | 388 KiB | 5.39 MiB | 4.05 MiB | 1.56 MiB | 0.90 MiB | **~12.3 MiB** |
| `1280×720` | 388 KiB | 5.39 MiB | 15.82 MiB | 1.59 MiB | 1.75 MiB | **~24.9 MiB** |
| `1920×1088` | 388 KiB | 11.95 MiB | **35.86 MiB** | 1.65 MiB | 2.66 MiB | **~52.5 MiB** |

> **1080p 内存注意**：SM4450 Venus 走 SMMU（`dma_alloc_attrs` 无需大片物理连续 CMA），但 `BUF_COMV` 按 `MAX_DPB=18` 预分配仍达 35.86 MiB；阶段 1/2 可先按 `MAX_DPB=18` 跑通，阶段 3 可结合 `FWDBG` 黄金尺寸日志确认固件是否接受按实际 `dec->count` 动态重分配以节省 ~15–20 MiB。

---

### 1.4 码流格式、输出布局、PSC、DPB 重排与 EOS/恢复一致性核查

| 机制 | HEVC 8-bit 与 H.264 8-bit 是否同构 | 关键细节与依据 |
|---|---|---|
| **码流格式** | **同构（Annex-B）** | V4L2 `V4L2_PIX_FMT_HEVC` 为 Annex-B 字节流（`00 00 00 01` 起始码），首个解码包携带 **VPS(NAL 32) + SPS(NAL 33) + PPS(NAL 34) + IDR/CRA(NAL 19/20/21)**；后续帧每缓冲 1 个 AU（Access Unit）。固件 `h265DecProcessNAL`、`h265VspParseVps`、`ox_h265VspParseSps`、`ox_h265VspParsePps` 直接解析 Annex-B。 |
| **输出布局（NV12 8-bit）** | **同构** | `stride = ALIGN(width, 128)`，`scanlines = ALIGN(height, 32)`，`sizeimage = stride * scanlines * 3 / 2`，`PROP_COLOR = 1`。`vdec_try_fmt_common()` 与 `setup_raw()`（`hfi_gen2_dec.c:351-365`）逻辑直接匹配。 |
| **coded 宽高对齐差异** | **需注意（8 vs 16 vs 32）** | H.264 编码宽高必为 16 倍数（`640×360` → `640×368 + bottom_crop=8`）；HEVC SPS 允许 8 倍数（`640×360` → 极可能 `coded=640×360, crop=0,0,0,0`），而 `iris_hfi_gen2_command.c:186` 对初始 `PROP_RESOLUTION` 使用 `ALIGN(dim, 32)`。若固件对 `1280×720` 返回 `coded=1280×736`（32 对齐），现有 `hfi_gen2_dec.c:586` 的 `ev.height > ALIGN(inst->out_height, 16)` 会误判 `-ERANGE`！**方案**：对 HEVC 使用 `codec_align = 32` 计算初始 `dec->width/height` 与 `settings_change` 上界检查（并在实验 E2 验证固件实际返回的 `coded` 宽高）。 |
| **PSC / `settings_change`** | **同构 + 2 个新增字段** | 触发条件仍为 `CMD_CHANGE (0x0100000c)` + `PORT_BS`；HEVC 需在 `decode_reply()` 解析 `PROP_TIER` 与 `PROP_BIT_DEPTH`，并在 `settings_change()` 校验 `dec->bit_depth == 0x00080008`。`CMD_RESUME` + `EVT_SYS_EVENT_CHANGE` + `0027` 的 `vdec_gen2_wait_reconf()` 流程完全复用。 |
| **DPB 与 B 帧重排** | **同构** | `PROP_ORDER = 0`（display order output），固件内 `vfw_h265_dpb.c` + `h265DpbPopOnePic` 自动按 POC 重排并把对应输入 `timestamp` 回传至 `BUF_RAW` 的 `buffer_done()`；`PIC_CRA(0x10) / PIC_BLA(0x20)` 已在 `hfi_gen2_dec.c:657` 归为 `V4L2_BUF_FLAG_KEYFRAME`。 |
| **DRAIN / EOS** | **同构** | `CMD_DRAIN (0x01000007)` → 固件冲刷 DPB，末帧 `BUF_RAW` 带 `BUF_LAST = BIT(28)` → `V4L2_BUF_FLAG_LAST` + `V4L2_EVENT_EOS`。 |
| **电源 / PM / 恢复** | **完全复用** | `0026` 的 `VCODEC0` 电源域、`venus_pm_acquire_core()`、会话引用计数、超时恢复与 `hfi_venus.c` 热复用/冷唤醒完全 codec 无关。 |

---

## 2. 从 H.264 路径到 HEVC 8-bit 的差异清单（逐文件 / 逐函数）

### 2.1 无需修改、直接复用的模块（Codec 无关）

| 文件 | 复用依据 |
|---|---|
| `drivers/media/platform/qcom/venus/hfi_gen2.c` / `hfi_gen2.h` | 系统初始化（`GEN2_INIT/VERSION/DEBUG/POWER/PC_PREP`）、系统应答解析与 `venus_gen2_dec_open(inst, codec)` 原型**已接收 `u32 codec` 参数**，无需修改。 |
| `drivers/media/platform/qcom/venus/hfi_venus.c` | Gen2 命令/消息队列读写、IRQ 分发、suspend/resume、恢复流程完全 codec 无关。 |
| `drivers/media/platform/qcom/venus/pm_helpers.c` | `0026` 绑定的 `VCODEC0` 电源管理完全 codec 无关。 |
| `drivers/media/platform/qcom/venus/hfi.c` | `to_codec_type()`（L43）已将 `V4L2_PIX_FMT_HEVC` 映射为 `HFI_VIDEO_CODEC_HEVC (0x2000)`。 |
| `drivers/media/platform/qcom/venus/helpers.c` | `venus_helper_check_codec()`（L76）与 `venus_helper_get_framesz()`（L1100）均已支持 `V4L2_PIX_FMT_HEVC`。 |
| `drivers/media/platform/qcom/venus/hfi_platform_v4.c` | `caps_lite[1]`（L273–291）与 `codec_freq_data_lite`（L408）均已内置 HEVC DEC 条目。 |
| `drivers/media/platform/qcom/venus/vdec.c`（大部分） | `vdec_formats[VENUS_FMT_HEVC]`（L71–76，含 `V4L2_FMT_FLAG_DYN_RESOLUTION`）、`vdec_gen2_start/release`（L1249–1361）、`vdec_gen2_wait_reconf`（L257，`0027` FFmpeg 兼容）、vb2 队列、DRAIN/EOS 事件全部直接复用。 |

### 2.2 需要修改的文件与函数清单

| 文件 | 函数 / 位置 | 当前行为（仅 H.264） | HEVC 8-bit 修改方案 | 所属阶段 |
|---|---|---|---|---|
| `venus/vdec.c` | `vdec_supported()` (L116–121) | 仅放行 `V4L2_PIX_FMT_H264` 与 `V4L2_PIX_FMT_NV12` | 增加 `fmt->pixfmt == V4L2_PIX_FMT_HEVC` | 阶段 1 |
| `venus/vdec.c` | `vdec_s_fmt()` (L428 附近) | 设置 `inst->fmt_out = fmt`，未在 `STREAMON` 前同步更新 `inst->hfi_codec`（`vdec_inst_init` 默认设为 `H264`） | 在 `OUTPUT_MPLANE` 分支同步更新 `inst->hfi_codec = to_codec_type(fmt->pixfmt)`（若非 0），确保 `S_FMT` 后的能力查询、时钟频率与 `vdec_gen2_start` 一致（注：`vdec_gen2_start` 调 `hfi_session_init(inst, inst->fmt_out->pixfmt)` 也会写入 `inst->hfi_codec`，提前同步更规范） | 阶段 1 |
| `venus/hfi_gen2_dec.c` | 宏定义区 (L22–74) | 无 `PROP_TIER`、`PROP_BIT_DEPTH`、`CODEC_AVC/HEVC`、`BIT_DEPTH_8` | 新增：`PROP_TIER 0x03000109`、`PROP_BIT_DEPTH 0x0300010f`、`CODEC_DEC_AVC 1`、`CODEC_DEC_HEVC 3`、`BIT_DEPTH_8 ((8 << 16) \| 8)` | 阶段 1 |
| `venus/hfi_gen2_dec.c` | `struct venus_gen2_dec` (L102–123) | 无 `codec`、`tier`、`bit_depth` 字段 | 新增 `u32 codec;`、`u32 tier;`、`u32 bit_depth;`（及辅助内联 `is_hevc(dec)`） | 阶段 1 |
| `venus/hfi_gen2_dec.c` | `venus_gen2_dec_open()` (L281–322) | L287 仅允许 `codec == HFI_VIDEO_CODEC_H264`；L294 固定 `ALIGN(..., 16)`；L301 固定 `level = 11`；L316 写死 `PROP_CODEC = 1` | 1) 允许 `HFI_VIDEO_CODEC_H264` 与 `HFI_VIDEO_CODEC_HEVC`；<br>2) `dec->codec = codec`，`align = is_hevc ? 32 : 16`；<br>3) HEVC 初始值：`profile = 0` (`MAIN`)、`level = 7` (`LEVEL_5`)、`tier = 0` (`MAIN`)、`bit_depth = BIT_DEPTH_8`；<br>4) `PROP_CODEC` 发送 `is_hevc ? CODEC_DEC_HEVC : CODEC_DEC_AVC`；<br>5) `trace_probe` 打印 `AVC` / `HEVC` | 阶段 1 |
| `venus/hfi_gen2_dec.c` | `start_input()` (L332–346) | L336 `BUF_PERSIST` 写死 `288 * 512` | 按 codec 分派：`is_hevc ? 397312 : (288 * 512)` | 阶段 1 |
| `venus/hfi_gen2_dec.c` | `scratch()` (L213–238) | 仅含 H.264 4 个内部缓冲公式 | 拆分为 `scratch_avc()`（原逻辑不变）与 `scratch_hevc()`（按 §1.3 精确实现 `BUF_BIN/COMV/NON_COMV/LINE`），`scratch()` 按 `is_hevc` 分派；`trace_probe` 下打印 4 项字节数 | 阶段 1 |
| `venus/hfi_gen2_dec.c` | `subscribe()` (L240–279) | 仅 H.264 `change[]`（含 `PROP_CODED`/`PROP_POC`） | 增加 `change_hevc[] = { 1, PROP_RESOLUTION, PROP_CROP, PROP_BIT_DEPTH, PROP_MIN_COUNT, PROP_PROFILE, PROP_LEVEL, PROP_TIER, PROP_SIGNAL }`；HEVC 发送 `PROP_BIT_DEPTH`（`PAY_U32`）和 `PROP_TIER`（`PORT_BS ? PAY_ENUM : PAY_U32`），跳过 `PROP_CODED` 与 `PROP_POC` | 阶段 1 |
| `venus/hfi_gen2_dec.c` | `decode_reply()` (L765–795) | 未处理 `PROP_TIER` 与 `PROP_BIT_DEPTH` | `switch (pkt->type)` 新增 `case PROP_TIER: dec->tier = data[0]; break;` 与 `case PROP_BIT_DEPTH: dec->bit_depth = data[0]; break;` | 阶段 1 |
| `venus/hfi_gen2_dec.c` | `settings_change()` (L563–608) | L585–586 固定 `ALIGN(..., 16)`；未检查 `bit_depth` | 1) HEVC 下检查 `dec->bit_depth != BIT_DEPTH_8` 时打印 warn 并返回 `-EOPNOTSUPP`（显式拒绝 10-bit）；<br>2) 尺寸上界使用 `align = is_hevc ? 32 : 16`；<br>3) `trace_probe` 的 `PSC` 日志追加 `codec=%s prof=%u lvl=%u tier=%u bd=%#x` | 阶段 1 |
| `venus/hfi_gen2_dec.c` | `settings_change()`（动态 scratch 重分配，可选） | `out_width/height` 过小时直接 `-ERANGE`（如用户态先 `S_FMT(0x0)`） | 当 `ev.width * ev.height <= 8160 * 256` 且未超过硬件上限时，先释放旧 `BIN/COMV/NON_COMV/LINE` 并按新 `dec->width/height` 重建 scratch（需确认固件在 PSC 暂停态是否允许重发 scratch，或参考 `iris` 的 release+requeue 时序） | 阶段 3（可选增强） |
| `venus/vdec_ctrls.c` | `vdec_op_s_ctrl()`、`vdec_op_g_volatile_ctrl()`、`vdec_ctrl_init()` | 仅有 MPEG4/H264/VP8/VP9 的 profile/level 控件，无 HEVC 控件 | 注册 `V4L2_CID_MPEG_VIDEO_HEVC_PROFILE`（仅掩码 `MAIN \| MAIN_STILL_PICTURE`，不含 `MAIN_10`）、`V4L2_CID_MPEG_VIDEO_HEVC_LEVEL`（`LEVEL_1 .. LEVEL_4_1`，或至 `LEVEL_5`）、`V4L2_CID_MPEG_VIDEO_HEVC_TIER`（`MAIN \| HIGH`），`ctrl_handler` 容量从 `12` 扩至 `16`，供 `v4l2-compliance` 与 GStreamer caps 探测 | 阶段 3 |

### 2.3 对 `v4l2-compliance` 与用户态枚举的影响

- `VIDIOC_ENUM_FMT(OUTPUT_MPLANE)` 将在 `H264` 之外额外列出 `HEVC`（flags 含 `V4L2_FMT_FLAG_COMPRESSED | V4L2_FMT_FLAG_DYN_RESOLUTION`）。
- `VIDIOC_ENUM_FMT(CAPTURE_MPLANE)` 保持只枚举 `NV12`（不含 `P010` / `QC10C` / `QC08C`），确保用户态（GStreamer `v4l2h265dec`、FFmpeg `hevc_v4l2m2m`）明确协商 8-bit 线性 NV12。
- `VIDIOC_ENUM_FRAMESIZES(V4L2_PIX_FMT_HEVC)` 自动走 `caps_lite[1]` 返回 `128..1920 × 128..1920`（step 2）。
- 阶段 3 补齐 `V4L2_CID_MPEG_VIDEO_HEVC_{PROFILE,LEVEL,TIER}` 后，GStreamer `v4l2h265dec` 可精确宣告 `profile=(string){ main, main-still-picture }`，防止向硬解器喂入 `main-10` 流。

---

## 3. 分阶段实施计划（3 阶段 / 3 个独立可验收小补丁）

每阶段均保持 H.264 零回归（`m14-venus-multiframe` 3-pass 与 `ffmpeg h264_v4l2m2m` 必跑），且可单独回退。

### 阶段 1（补丁 `0028`）：HEVC 8-bit 协议打通 + 单帧验证（`OPEN → START → PSC → 1 帧位精确`）

- **改动范围**：
  - `drivers/media/platform/qcom/venus/vdec.c`：`vdec_supported()` 放行 `V4L2_PIX_FMT_HEVC`；`vdec_s_fmt()` 同步 `inst->hfi_codec`。
  - `drivers/media/platform/qcom/venus/hfi_gen2_dec.c`：新增 `PROP_TIER` / `PROP_BIT_DEPTH` / `CODEC_DEC_HEVC=3` / `BIT_DEPTH_8`；参数化 `venus_gen2_dec_open()`、`start_input()`、`scratch()`（新增 `scratch_hevc()`）、`subscribe()`、`decode_reply()`、`settings_change()`（校验 `bit_depth == BIT_DEPTH_8`）。
- **新增 `trace_probe=1` 诊断日志**：
  - `T2r5 OPEN sid=%x HEVC %ux%u`
  - `T2r5 SCRATCH_HEVC sid=%x bin=%u comv=%u non_comv=%u line=%u`
  - `T2r5 PSC sid=%x coded=%ux%u crop=%u,%u,%u,%u min=%u prof=%u lvl=%u tier=%u bd=%#x`
- **测试工具**：
  - 扩展 `tools/m14-venus-multiframe.c`（或复制轻量版 `tools/m14-venus-hevc.c`），增加 `--codec h264|hevc` 参数：
    - `OUTPUT_MPLANE` `pixelformat = V4L2_PIX_FMT_HEVC`；
    - Annex-B AU 切分器支持 HEVC NAL header（2 字节：`nal_type = (b[0] >> 1) & 0x3f`）：将 `VPS(32) / SPS(33) / PPS(34) / AUD(35) / PREFIX_SEI(39)` 与紧随其后的 VCL slice（`0..21`，`first_slice_segment_in_pic_flag = b[2] & 0x80`）合并为同一 AU；
    - 支持 `--frames 1` 单帧模式（先测 1 帧 IDR）与完整多帧模式。
- **Operator 上机验收命令**：
  ```bash
  # 1) 确认 /dev/video1 枚举出 HEVC
  v4l2-ctl -d /dev/video1 --list-formats-out
  # 2) 开启 trace_probe=1 跑 320x256 单帧 IDR 并核对 SHA-256 与 dmesg
  echo 1 | sudo tee /sys/module/venus_core/parameters/trace_probe
  sudo dmesg -C
  ./venus-hevc /dev/video1 clip_320x256_hevc_idr1.h265 ref_320x256_hevc_idr1.nv12 320 256 --frames 1 --passes 1
  dmesg | grep -E 'T2r|venus|FWDBG|HEVC|PSC'
  ```
- **期望验收输出（PASS 行格式）**：
  - `v4l2-ctl` 输出包含 `'HEVC' (HEVC, compressed)`；
  - 测试程序输出：`PASS codec=hevc res=320x256 frames=1/1 pass=1/1 sha256_match=1/1`；
  - `dmesg` 无 `HEVC is not supported in this core`、无 `SESSION_ERROR`、无 `SYS_ERROR`、无 `insufficient memory`，可见 `T2r5 OPEN ... HEVC` → `T2r5 PSC ... bd=0x80008` → `BUF_RAW done`。
- **回退 / 风险点**：若命中 `"HEVC is not supported in this core."` 则说明硬件 fuse 屏蔽（立即停止 HEVC 线）；若 `FWDBG` 报错某个 scratch 尺寸不足，依据 `FW golden buffer size` 调整对应公式。

---

### 阶段 2（补丁 `0029`）：多帧 I+P / I+P+B、位精确 SHA-256、DPB 重排、EOS/DRAIN 与热/冷多次会话

- **改动范围**：
  - 依据阶段 1 实测日志修复可能暴露的边角问题：
    - `640×360`（8 像素高度非 16 对齐）的 `coded` / `crop` / `setup_raw` 校验；
    - B 帧重排下的 `timestamp` / `V4L2_BUF_FLAG_{KEYFRAME,PFRAME,BFRAME}` / `V4L2_BUF_FLAG_LAST` 校验；
    - 若连续多帧出现 `BUF_COMV` / `BUF_LINE` / `DPB` 告警则修正尺寸与释放时序；
    - 确认 `trace_probe=0`（默认）时 `dmesg` 零刷屏。
- **新增 `trace_probe=1` 诊断日志**（仅在异常或首末帧打印）：
  - `buffer_done` 中记录 `pic_type` 与 `BUF_LAST` 统计；确认关闭后 `trace_probe=N` 下 `dmesg` 零新增 `T2r` 行。
- **测试工具与素材**：
  - 同一 `venus-hevc` 工具跑 4 组用例（均 3 pass：Pass 1 冷启动 → Pass 2 热复用 `<1s` → Pass 3 休眠 `>5s` 触发 runtime suspend 后冷唤醒）：
    1. `320×256` HEVC Main 8-bit，`-bf 0`（I+P，24 帧 / 2 GOP）；
    2. `320×256` HEVC Main 8-bit，含 B 帧（`bframes=3`，24 帧 / 2 GOP，检验 POC 重排与时间戳单调性）；
    3. `640×360` HEVC Main 8-bit，含 B 帧（60 帧 / 2 GOP，检验非 16 对齐高度 + `crop`）；
    4. 10-bit 负向用例（`yuv420p10le`，验证驱动干净返回错误且**不触发**固件崩溃/看门狗，之后 H.264 与 HEVC 8-bit 会话仍可正常解码）。
- **Operator 上机验收命令**：
  ```bash
  echo 0 | sudo tee /sys/module/venus_core/parameters/trace_probe
  ./venus-hevc /dev/video1 clip_320x256_ip.h265    ref_320x256_ip.nv12    320 256 --passes 3
  ./venus-hevc /dev/video1 clip_320x256_ipb.h265   ref_320x256_ipb.nv12   320 256 --passes 3
  ./venus-hevc /dev/video1 clip_640x360_ipb.h265   ref_640x360_ipb.nv12   640 360 --passes 3
  # 回归 H.264 3-pass
  ./venus-multiframe /dev/video1 clip_h264.h264 ref_h264.nv12 320 256
  ```
- **期望验收输出（PASS 行格式）**：
  - `PASS codec=hevc res=320x256 mode=ip  frames=24/24 passes=3/3 sha256_match=72/72 pts_mono=ok`
  - `PASS codec=hevc res=320x256 mode=ipb frames=24/24 passes=3/3 sha256_match=72/72 pts_mono=ok`
  - `PASS codec=hevc res=640x360 mode=ipb frames=60/60 passes=3/3 sha256_match=180/180 pts_mono=ok`
  - 10-bit 负向用例：`PASS codec=hevc10_reject expected_err=1 post_recovery_hevc8=ok`
  - `dmesg` 无 `T2r` 刷屏、无 `WD_TIMEOUT`、无 `SYS_ERROR`。

---

### 阶段 3（补丁 `0030`）：720p/1080p、GStreamer `v4l2h265dec` / FFmpeg `hevc_v4l2m2m` / `mpv` 与 HEVC V4L2 控件（含可选动态 scratch）

- **改动范围**：
  - `drivers/media/platform/qcom/venus/vdec_ctrls.c`：新增 `V4L2_CID_MPEG_VIDEO_HEVC_{PROFILE,LEVEL,TIER}`（仅暴露 8-bit Main / Main Still Picture）；更新 `vdec_op_s_ctrl()` 与 `vdec_op_g_volatile_ctrl()`。
  - `drivers/media/platform/qcom/venus/hfi_gen2_dec.c`（可选增强，同时解决 `M14-T4-rpi-ffmpeg-review.md` 记录的 `S_FMT(0x0)` 痛点）：
    - 在 `settings_change()` 中当 `ev.width/height` 大于初始 `out_width/height` 但 `<= 1920×1088`（`8160` MB）时，支持释放并按实际分辨率重分配 scratch（以及 1080p 时验证是否需按实际 `dec->count` 裁剪 `BUF_COMV`）。
    - *注意*：动态 scratch 重分配前须确认 Ravelin 2.6 固件是否接受 PSC 期间 `RELEASE_BUFFER` + 重新 `CMD_BUFFER(BIN/COMV/NON_COMV/LINE)`；若不支持，退回只做控件 + 常规 720p/1080p 验收。
- **Operator 上机验收命令**：
  ```bash
  # 1) Stock Debian ffmpeg hevc_v4l2m2m (720p & 1080p) vs 软件解码 framemd5 位精确对比
  ffmpeg -v error -c:v hevc_v4l2m2m -i clip_1280x720_hevc.mp4 -f framemd5 /tmp/hw_720p.md5
  ffmpeg -v error -c:v hevc         -i clip_1280x720_hevc.mp4 -f framemd5 /tmp/sw_720p.md5
  diff -u /tmp/sw_720p.md5 /tmp/hw_720p.md5

  ffmpeg -v error -c:v hevc_v4l2m2m -i clip_1920x1080_hevc.mp4 -f framemd5 /tmp/hw_1080p.md5
  ffmpeg -v error -c:v hevc         -i clip_1920x1080_hevc.mp4 -f framemd5 /tmp/sw_1080p.md5
  diff -u /tmp/sw_1080p.md5 /tmp/hw_1080p.md5

  # 2) GStreamer v4l2h265dec
  gst-launch-1.0 filesrc location=clip_1280x720_hevc.mp4 ! qtdemux ! h265parse ! v4l2h265dec ! \
    video/x-raw,format=NV12 ! checksumsink hash=sha256

  # 3) mpv 硬解播放（v4l2m2m-copy）+ seek（若有显示环境 / --vo=null 测解码通路）
  mpv --no-config --vo=null --ao=null --hwdec=v4l2m2m-copy --msg-level=vd=v clip_1280x720_hevc.mp4

  # 4) rpi-ffmpeg (/opt/ffmpeg-venus) hevc_v4l2m2m 路径核对（如已装）
  /opt/ffmpeg-venus/bin/ffmpeg -v error -c:v hevc_v4l2m2m -i clip_1280x720_hevc.mp4 -f null -
  ```
- **期望验收输出（PASS 行格式）**：
  - `PASS ffmpeg_hevc_v4l2m2m res=1280x720 frames=60/60 framemd5_diff=0`
  - `PASS ffmpeg_hevc_v4l2m2m res=1920x1080 frames=60/60 framemd5_diff=0`
  - `PASS gst_v4l2h265dec res=1280x720 frames=60/60 sha256_match=60/60`
  - `PASS mpv_hevc_v4l2m2m_copy res=1280x720 hwdec_active=yes`
  - H.264 回归全通过（`m14-venus-multiframe` + `ffmpeg h264_v4l2m2m` + `gst v4l2h264dec`）。

---

## 4. 测试素材生成方案与位精确参考校验

### 4.1 手机 Debian Trixie rootfs 工具链核查（只读证据）

核查设备快照 `backup/m14/20261227-T3/dpkg-installed.txt` 与 Debian Trixie `apt-cache show libavcodec-extra61`：
- **已预装编码/解码与用户态组件**：
  - `ffmpeg 7:7.1.6-0+deb13u1`、`libavcodec-extra61`
  - **`libx265-215 4.1-2`**（`libavcodec61` / `libavcodec-extra61` 直接 `Depends: libx265-215`，因此机载系统 `ffmpeg` **预期已内建 `libx265` 编码器**，无需额外装包！仍列为实验 E0 第一项由 Operator 在机上确认）
  - `gstreamer1.0-plugins-good`（含 `v4l2h265dec`）、`gstreamer1.0-plugins-bad`（含 `h265parse`）
  - `mpv 0.40.0`、`v4l-utils`
  - `/opt/ffmpeg-venus`（`rpi-ffmpeg` 7.1.6，来自 `M14-T4-rpi-ffmpeg-review.md`）
- **若某环境缺少 `libx265` 的备选**：Debian 下安装 `x265`（或确认 `libavcodec61` 未被精简）；若宿主机无 `ffmpeg`，可直接在手机上生成（320×256 / 640×360 仅 24–60 帧，ARM64 软编耗时 < 2 秒）。

### 4.2 测试片生成命令（全部 8-bit Main Profile，`yuv420p`）

统一生成 **Annex-B（`.h265`，供裸 V4L2 工具 `venus-hevc`）** 与 **MP4（`.mp4`，供 `ffmpeg` / `gst` / `mpv`）**，所有测试片均满足 `≥24 帧`、`2 GOP`（`keyint=12` 或 `30`），并在关键帧前强制重复 VPS/SPS/PPS（`repeat-headers=1`）：

```bash
mkdir -p /tmp/m14-hevc8 && cd /tmp/m14-hevc8

# 1) 阶段 1：320x256 单帧 IDR（VPS+SPS+PPS+IDR，无 B 帧）
ffmpeg -y -f lavfi -i testsrc2=size=320x256:rate=24:duration=1 \
  -frames:v 1 -pix_fmt yuv420p -c:v libx265 -profile:v main \
  -x265-params "profile=main:level-idc=30:keyint=12:min-keyint=12:bframes=0:repeat-headers=1:annexb=1" \
  -f hevc clip_320x256_idr1.h265

# 2) 阶段 2a：320x256 多帧 I+P（24 帧 / 2 GOP，-bf 0）
ffmpeg -y -f lavfi -i testsrc2=size=320x256:rate=24:duration=1 \
  -frames:v 24 -pix_fmt yuv420p -c:v libx265 -profile:v main \
  -x265-params "profile=main:level-idc=30:keyint=12:min-keyint=12:scenecut=0:bframes=0:repeat-headers=1:annexb=1" \
  -f hevc clip_320x256_ip.h265

# 3) 阶段 2b：320x256 多帧 I+P+B（24 帧 / 2 GOP，bframes=3，测 POC 重排 + 开放/闭合 GOP）
ffmpeg -y -f lavfi -i testsrc2=size=320x256:rate=24:duration=1 \
  -frames:v 24 -pix_fmt yuv420p -c:v libx265 -profile:v main \
  -x265-params "profile=main:level-idc=30:keyint=12:min-keyint=12:scenecut=0:open-gop=0:bframes=3:b-adapt=0:repeat-headers=1:annexb=1" \
  -f hevc clip_320x256_ipb.h265

# 4) 阶段 2c：640x360 多帧 I+P+B（60 帧 / 2 GOP，测高度非 16 对齐 + MP4/Annex-B 双封装）
ffmpeg -y -f lavfi -i testsrc2=size=640x360:rate=30:duration=2 \
  -frames:v 60 -pix_fmt yuv420p -c:v libx265 -profile:v main \
  -x265-params "profile=main:level-idc=31:keyint=30:min-keyint=30:scenecut=0:open-gop=0:bframes=3:b-adapt=0:repeat-headers=1" \
  clip_640x360_ipb.mp4
ffmpeg -y -i clip_640x360_ipb.mp4 -c:v copy -bsf:v hevc_mp4toannexb -f hevc clip_640x360_ipb.h265

# 5) 阶段 3a：1280x720（720p，60 帧 / 2 GOP，stage=1 边界）
ffmpeg -y -f lavfi -i testsrc2=size=1280x720:rate=30:duration=2 \
  -frames:v 60 -pix_fmt yuv420p -c:v libx265 -profile:v main \
  -x265-params "profile=main:level-idc=40:keyint=30:min-keyint=30:scenecut=0:open-gop=0:bframes=3:repeat-headers=1" \
  clip_1280x720_hevc.mp4

# 6) 阶段 3b：1920x1080（1080p，60 帧 / 2 GOP，stage=2 + 最大 8160 MB 上限）
ffmpeg -y -f lavfi -i testsrc2=size=1920x1080:rate=30:duration=2 \
  -frames:v 60 -pix_fmt yuv420p -c:v libx265 -profile:v main \
  -x265-params "profile=main:level-idc=41:keyint=30:min-keyint=30:scenecut=0:open-gop=0:bframes=3:repeat-headers=1" \
  clip_1920x1080_hevc.mp4

# 7) 负向验证片：320x256 HEVC 10-bit（Main10，仅用于验证驱动干净拒绝、不崩溃）
ffmpeg -y -f lavfi -i testsrc2=size=320x256:rate=24:duration=1 \
  -frames:v 4 -pix_fmt yuv420p10le -c:v libx265 -profile:v main10 \
  -x265-params "profile=main10:keyint=4:bframes=0:repeat-headers=1:annexb=1" \
  -f hevc clip_320x256_main10_reject.h265
```

> **提示**：还可额外用 `open-gop=1`（产生 `CRA` 关键帧，NAL type 21）编一条 24 帧流，专门验证 `hfi_gen2_dec.c:657` 的 `PIC_CRA -> V4L2_BUF_FLAG_KEYFRAME` 映射与首次 PSC 行为。

### 4.3 位精确参考 NV12 生成与逐帧 SHA-256 校验方法

沿用 `tools/m14-venus-multiframe.c`（以及 `dragon-q6a/kodi-iris/tests/bitexact.sh`）的做法：
1. **生成紧密打包（packed）参考 NV12**（`W×H` Y 平面 + `W×(H/2)` 交错 UV 平面，无 padding）：
   ```bash
   for f in clip_320x256_idr1 clip_320x256_ip clip_320x256_ipb clip_640x360_ipb; do
     ffmpeg -y -c:v hevc -i "${f}.h265" -pix_fmt nv12 -f rawvideo "${f}.ref.nv12"
   done
   ```
2. **驱动输出去 padding 后逐帧 SHA-256 比对**：
   - 硬件 CAPTURE 缓冲为 `bytesperline = ALIGN(W, 128)`，`scanlines = ALIGN(H, 32)`（例如 `320×256` 的 stride=384、scanlines=256；`640×360` 的 stride=640、scanlines=384）；
   - UV 平面起始偏移为 `bytesperline * scanlines`；
   - 按 `crop.width × crop.height` 逐行提取 Y（前 `crop.height` 行、每行 `crop.width` 字节）与 UV（前 `crop.height / 2` 行、每行 `crop.width` 字节），计算 SHA-256 并与 `.ref.nv12` 同帧的 SHA-256 逐字节比对（HEVC 规范是确定性整数反变换 + 确定性去块/SAO 滤波，8-bit 硬解与软件参考**必须 100% bit-exact**）。
3. **FFmpeg 级校验**：直接对比 `ffmpeg -c:v hevc_v4l2m2m -i ... -f framemd5` 与 `ffmpeg -c:v hevc -i ... -f framemd5`（要求 `diff` 为空，且帧数完全一致）。

---

## 5. 风险、未决点与 Operator 上机只读实验清单

### 5.1 核心风险与未决点

| 编号 | 风险 / 未决点 | 影响 | 应对 / 验证手段 |
|---|---|---|---|
| **R1** | **SM4450 硅片 Fuse 是否放行 HEVC 硬解**（`venus.mbn` `0x10b0d8` 有 `"HEVC is not supported in this core."`） | 若被 fuse 禁用则硬解不可用（致命） | 先查 Android vendor `media_codecs` XML（实验 E0），再由阶段 1 首包验证（实验 E1） |
| **R2** | **Ravelin 2.6 对 HEVC 初始 `PROP_RESOLUTION` 与 PSC 回包对齐要求**（8 vs 16 vs 32 倍数） | `640×360`（360 非 16/32 倍数）或 `1280×720`（720 非 32 倍数）若对齐不一致可能触发 `Invalid Bitstream Resolution` 或 `-ERANGE` | 阶段 1 `trace_probe=1` 实测 `320×256`、`640×360`、`1280×720` 的 PSC 回包（实验 E2） |
| **R3** | **Ravelin 2.6 `FW golden buffer size` 与 Iris VPU2 公式是否完全一致** | 若 `BUF_PERSIST/BIN/COMV/NON_COMV/LINE` 任一项偏小，固件会在 `START` 返回 `insufficient memory` | 开启 `trace_probe=1` 抓取 `FWDBG` 内建的 `Driver macro size vs FW HFI macro size vs FW golden buffer size` 行（实验 E1） |
| **R4** | **1080p 下 `BUF_COMV` 内存开销**（`MAX_DPB=18` 时单 buffer 35.86 MiB，5 项合计 ~52.5 MiB） | 内存紧张时 `dma_alloc_attrs()` 可能失败 | 阶段 3 实测 1080p 分配与并发（实验 E3），必要时按 PSC 实际 `dec->count` 裁剪 `COMV` |
| **R5** | **用户态初始 `S_FMT(0x0)` 导致 `PSC out of range`**（`M14-T4-rpi-ffmpeg-review.md` 已记录的既有问题） | `rpi-ffmpeg`/Firefox 若未在 `STREAMON` 前 `S_FMT` 到目标分辨率会返回 `-ERANGE` | 阶段 1/2 要求测试与标准 `ffmpeg` 先设正确分辨率；阶段 3 评估在 `settings_change()` 支持动态 scratch 重分配 |
| **R6** | **10-bit（Main10）码流误入 8-bit 解码器** | 若不拦截可能导致 `setup_raw` 错配或固件异常 | `settings_change()` 显式校验 `dec->bit_depth == BIT_DEPTH_8`，阶段 2 必测 Main10 负向用例与恢复 |
| **R7** | **Open-GOP (`CRA`) / 多 Tile / WPP 真实视频流兼容性** | 互联网 HEVC 片源常见 `CRA` 关键帧与多 tile | 阶段 2/3 加入 `open-gop=1` 与 `tiles` 测试片验证 |

### 5.2 需要 Operator 在设备上执行的只读实验清单

> 以下 E0 在**当前内核（不改任何驱动）**即可立即执行；E1–E3 在阶段 1/2/3 上机时配合只读观察/抓日志执行。

| 编号 | 目的 | 执行命令（设备上） | 期望观察到的输出 |
|---|---|---|---|
| **E0** | **（现在即可跑，纯只读）**确认机载 `ffmpeg` 已带 `libx265` / `hevc_v4l2m2m`、GStreamer 已带 `v4l2h265dec` / `h265parse`，以及 `/dev/video1` 当前格式与 Android vendor codec 声明（如有残留） | ```bash
ffmpeg -hide_banner -encoders | grep -i 265
ffmpeg -hide_banner -decoders | grep -iE 'hevc|265'
gst-inspect-1.0 h265parse | head -n 5
gst-inspect-1.0 v4l2h265dec | head -n 10
v4l2-ctl -d /dev/video1 --list-formats-out
ls -la /opt/ffmpeg-venus/bin/ffmpeg 2>/dev/null
``` | 1) `libx265` 与 `hevc_v4l2m2m` 均存在；<br>2) `h265parse` 存在；`v4l2h265dec` 目前尚不显示（因驱动尚未暴露 `V4L2_PIX_FMT_HEVC`，阶段 1 放行后应出现）；<br>3) `v4l2-ctl` 当前仅列 `H264`。 |
| **E1** | **（阶段 1 首测）**验证 SM4450 硅片未 fuse 禁用 HEVC、确认 `PROP_CODEC=3` + `PROP_TIER` + `PROP_BIT_DEPTH` 被固件接受，并抓取固件内建 `FWDBG` golden scratch 尺寸 | ```bash
echo 1 | sudo tee /sys/module/venus_core/parameters/trace_probe
sudo dmesg -C
./venus-hevc /dev/video1 /tmp/m14-hevc8/clip_320x256_idr1.h265 /tmp/m14-hevc8/clip_320x256_idr1.ref.nv12 320 256 --frames 1 --passes 1
dmesg | grep -E 'T2r|FWDBG|venus|HEVC|HFI_BUFFER'
``` | 1) **无** `HEVC is not supported in this core` / `Error in HFI_PROP_CODEC` / `Unsupported prop in subcribe list`；<br>2) 收到 `T2r5 PSC ... coded=320x256 crop=0,0,0,0 min=... prof=0 lvl=... tier=0 bd=0x80008`；<br>3) 如有 `FWDBG` golden buffer 日志，驱动 5 项尺寸均 `>= FW golden buffer size`；<br>4) 单帧 SHA-256 匹配。 |
| **E2** | **（阶段 1/2 对齐核查）**核实固件对 `640×360`（非 16/32 倍数高）与 `1280×720`（非 32 倍数高）在 PSC 中返回的 `PROP_RESOLUTION` 与 `PROP_CROP` 精确值 | ```bash
echo 1 | sudo tee /sys/module/venus_core/parameters/trace_probe
sudo dmesg -C
./venus-hevc /dev/video1 /tmp/m14-hevc8/clip_640x360_ipb.h265 /tmp/m14-hevc8/clip_640x360_ipb.ref.nv12 640 360 --frames 4 --passes 1
dmesg | grep -E 'T2r5 (OPEN|PSC|DPB)|setup_raw|out of range'
``` | 观察 `coded` 为 `640x360 crop=0,0,0,0` 还是 `640x368/384 + bottom_crop`，并确认 `setup_raw` `lines=384` 与 `inst->height` 完全一致、无 `setup_raw mismatch` 或 `PSC out of range`。 |
| **E3** | **（阶段 2/3 边界与稳定性）**验证 Main10 10-bit 干净拒绝且不影响后续会话，以及 1080p 内存分配峰值与持续帧率 | ```bash
# Main10 负向 + 后续恢复
./venus-hevc /dev/video1 /tmp/m14-hevc8/clip_320x256_main10_reject.h265 /dev/null 320 256 --frames 1 --passes 1; echo "rc=$?"
./venus-hevc /dev/video1 /tmp/m14-hevc8/clip_320x256_ip.h265 /tmp/m14-hevc8/clip_320x256_ip.ref.nv12 320 256 --passes 1
# 1080p 内存与解码时间
dmesg -C
time ffmpeg -v error -c:v hevc_v4l2m2m -i /tmp/m14-hevc8/clip_1920x1080_hevc.mp4 -f null -
dmesg | grep -iE 'venus|dma|oom|alloc|error'
``` | 1) Main10 非零退出且 `dmesg` 仅见 `bit_depth=0xa000a` 拒绝，**无** `SYS_ERROR`/`WD_TIMEOUT`，紧接的 HEVC 8-bit 正常 PASS；<br>2) 1080p 无 DMA 分配失败/OOM，60 帧总解码耗时 `< 2s`（≥30 fps）。 |
