# M14-T4（接手：Gemini，读码/设计任务）— HEVC 8-bit 硬件解码设计（只读代码 + 写设计，不改设备/不写驱动代码）

> **自包含任务包**。角色：**你=读代码/固件字符串/参考实现，产出 HEVC 8-bit（Main profile、8-bit）解码的设计文档与实施方案**；
> **Operator=之后按你的方案实现/上机**。本轮**只做设计与读码**（可写文档/小实验脚本，不改内核驱动、不碰设备、不 commit）。
> 范围：**仅 HEVC 8-bit 解码**；**不做 VP9、不做 AV1（固件不支持）、不做 10-bit、不做编码**。

## 0. 背景（已验收事实）
- 设备 Redmi 12 5G「sky」SM4450，vidc = **AR50-Lite**，固件 `firmware/qcom/venus-7.0/venus.mbn`
  （= Android `/vendor/firmware/venus_v7.mbn`，`video-firmware.2.6-466e8c…`），协议 **HFI Gen2**（非主线旧 HFI）。
- 主线 `drivers/media/platform/qcom/venus` 里我们已实现 **H.264 8-bit 解码 Gen2 后端**（补丁 `0018..0026`，已上机稳定）：
  - `hfi_gen2.c/h`：HFI Gen2 命令/包收发（`CMD_OPEN=0x01000003`、`CMD_CLOSE=0x01000004`、`CMD_START=0x01000005`、
    `CMD_STOP=0x01000006`、`CMD_DRAIN=0x01000007`、`CMD_RESUME=0x01000008`、`CMD_BUFFER=0x01000009`、
    `CMD_SUBSCRIBE=0x0100000b`、`CMD_CHANGE=0x0100000c`；`PROP_CODEC=0x03000100`、`PROP_COLOR=0x03000101`、
    `PROP_SECURE=0x03000102`、`PROP_RESOLUTION=0x03000103`、`PROP_STRIDE=0x03000104`、`PROP_CROP=0x03000105`、
    `PROP_PROFILE=0x03000107` …；`T2r3` 日志里有完整 PROP 列表/应答）；`SFR_ADDR` 需带 `VIDEO_ARCH_LX=1`。
  - `hfi_gen2_dec.c/h`：H.264 8-bit stateful 解码会话（`venus_gen2_dec_open/start/close/free`、`settings_change`
    （PSC / `0x100000c` → `EVT_SYS_EVENT_CHANGE`）、`buffer_done`（`0x1000009` type=1 输入/type=2 输出 NV12、
    `HFI_BUF_FW_FLAG_LAST`=BIT(28) 表示 EOS 末帧）、`decode_reply`（`HFI_PROP_PICTURE_TYPE` 0x03000162 → V4L2
    KEY/P/B 帧 flags）等）。
  - `vdec.c`：`vdec_gen2_start/release`、`vdec_gen2_release`、Gen2 的 `vdec_g_fmt/s_fmt`、`vdec_check_src_change`、
    vb2 队列（OUTPUT/CAPTURE）、DRAIN/EOS、`venus_pm_acquire_core()`；`pm_helpers.c`（0026：VCODEC0 电源绑定 `core_power_v4`）、
    `hfi_venus.c`（resume/suspend/recovery）、`core.h` 等。
  - 测试：`tools/m14-venus-first-frame.c`、`tools/m14-venus-multiframe.c`（24 帧 320×256 H.264、逐帧 NV12 SHA-256、
    3 次 pass：热复用/冷唤醒），日志 `docs/m14-video/logs/20261227-2149-multiframe-*`。
  - 参数 `venus_core.trace_probe`（默认 `N`）。
- **固件能力（重要）**：probe 上报 `codecs=5`、`dec=0x6002`、`enc=0x2002`（3 个解码条目 + 2 个编码条目）；
  固件字符串里确认有 **H.264、HEVC（`h265Dec_*` 等）、VP9** 解码实现，**没有 AV1**（0 处 av1 字符串）。
  → 本轮只做 **HEVC 8-bit 解码**；VP9/AV1/编码/10-bit 不做。

## 1. 任务：读码 + 设计 `HEVC 8-bit 解码`
产出一份可执行的 **`docs/m14-video/HEVC8-DESIGN.md`**（中文 + 关键英文标识），内容至少包含：
1. **固件/协议事实核查（只读）**：
   - 从 `firmware/qcom/venus-7.0/venus.mbn`（2.1 MB ELF/二进制，`strings` 可用；也可反查 `drivers/media/platform/qcom/iris/iris_hfi_gen2_*`、
     `out/tmp/ref/dragon-q6a`（WSL `/root/m14-ref/dragon-q6a`，QCS6490/VPU2.0 iris Gen2，支持 HEVC）与仓库历史日志，
     核对 HFI Gen2 的 HEVC 相关命令/属性：HEVC 的 codec id（OPEN 里的 `HFI_VIDEO_CODEC_HEVC` 在我们这版 Ravelin 2.6 ABI 里是多少？——
     可用 probe 返回的 codec 列表/`dec_codecs` 位或固件字符串/iris 定义交叉验证，写清依据）、HEVC 需要设置哪些 `PROP_*`
     （分辨率/stride/裁剪/profile/level/tier/colour/DPB 数量/…；哪些在 H.264 已用、哪些 HEVC 新增）、
     HEVC 码流格式（Annex-B，VPS/SPS/PPS，START_CODE 处理）、输出格式（NV12 8-bit，coded `ALIGN16` / lines `ALIGN32` 是否与 H.264 相同）、
     PSC/settings_change 语义、DPB/重排（POC/`HFI_PROP_PICTURE_TYPE`）、DRAIN/EOS、错误/恢复是否与 H.264 相同。
   - 固件对 HEVC 的限制/能力线索：最大分辨率/级别、tiles/WPP、8-bit vs 10-bit 支持范围（`strings` 里 HEVC 相关消息如
     "HEVC is not supported in this core."/profile 报错等，说明 SM4450 AR50-Lite 的 HEVC 8-bit 是否支持 720p/1080p/4K）。
   - 如信息不足，列出**需要 Operator 在设备上做的只读实验**（如 `trace_probe=1` 下把一个 HEVC 包喂进去看固件应答/错误码、
     `dmesg` 关键字），写成清单即可，**不要自己碰设备**。
2. **从 H.264 路径到 HEVC 的差异清单**（逐文件/逐函数）：
   - `hfi_gen2_dec.c`：`venus_gen2_dec_open()` 里的 `codec` 校验（当前只允许 H264）、`set_stage()` 的 `PROP_*` 序列、
     `settings_change()`（PSC 尺寸/裁剪/`min` DPB）、`buffer_done()`、`decode_reply()`（PICTURE_TYPE/位深/错误）、
     `venus_gen2_dec_start/close` 等需要怎样改/参数化；
   - `hfi_gen2.c/h`：是否要新增命令/prop 定义；
   - `vdec.c`：`vdec_supported()`/`vdec_formats[]`（HEVC 输出 pixfmt `V4L2_PIX_FMT_HEVC`）、`vdec_inst_init()`
     （`hfi_codec`）、`vdec_gen2_start/release` 与 buffer/vb2 队列、capabilities（`V4L2_CAP_VIDEO_M2M_MPLANE`、
     `V4L2_FMT_FLAG_DYN_RESOLUTION`、`V4L2_PIX_FMT_HEVC` 枚举与 `V4L2_PIX_FMT_NV12` 捕获）、`v4l2-compliance` 影响；
   - 哪些是 codec 无关、可直接复用（电源/PM/多帧/恢复/事件/DMA/测试框架）。
3. **分阶段实施计划**（建议切 2–3 个小补丁/轮次，每轮可单独上机验收）：
   - 阶段 1：HEVC 8-bit 单帧（IDR + VPS/SPS/PPS，320×256 或 640×360），`ffmpeg`/`x265` 生成测试片与参考 NV12 校验，
     探测 `OPEN/START/PSC` 是否与 H.264 同构；
   - 阶段 2：多帧（I+P/B、≥24 帧，逐帧位精确、EOS/DRAIN、DPB 重排时间戳/PICTURE_TYPE）、多次会话（热复用/冷唤醒）；
   - 阶段 3：720p/1080p、GStreamer `v4l2h265dec`/ffmpeg 路径、DRC/seek（可选）；
   - 每阶段：改哪些文件/函数（具体到名字）、增加哪些 trace（`trace_probe` 下）、测试程序（新 `tools/m14-venus-hevc.c` 或扩展
     `m14-venus-multiframe.c` 加 codec 参数/素材）、Operator 上机验收命令与期望输出（PASS 行格式）、回退/风险点。
4. **测试素材与参考**：
   - 确认 Debian rootfs 上 `ffmpeg` 是否有 `libx265` 编码器（`ffmpeg -encoders | grep -i 265`；若没有，写出需装哪个包/或用
     主机生成后拷入）；给出生成 HEVC 8-bit Annex-B/MP4 测试片命令（Main profile、`-bf 0`/带 B 帧两种、320×256 与 640×360，
     ≥24 帧、2 GOP），以及参考 NV12 的取得/校验方法（沿用 `tools/m14-venus-multiframe.c` 的 SHA-256 做法）。
   - 可用的代码参考：`drivers/media/platform/qcom/iris/iris_hfi_gen2_{command,response,packet}.c`、
     `iris_hfi_gen2_defines.h`、`iris_vdec.c`（HEVC 的 HFI 命令/属性/DPB 处理）；本地 `out/tmp/ref/dragon-q6a`；
     树内 `venus` 现有 H.264 Gen2 实现与 `tools/m14-venus-multiframe.c`；日志 `docs/m14-video/logs/`。
5. **风险 / 未知点 / 需要 Operator 配合的只读实验清单**（明确写出每条想验证什么、期望看到什么）。

## 2. 约束 / 红线
- **只读 + 写设计文档**：不改内核源码/补丁（不改 `kernel/patches-build/extra/*`，不加新补丁）、不改 DTS/固件/构建脚本/rootfs、
  不碰设备、不 commit/push。允许写 `docs/m14-video/HEVC8-DESIGN.md`（及可选的小分析脚本放 `out/tmp/`）。
- 不碰 VP9 / AV1 / 10-bit / 编码。
- 结论要有依据（文件/行号/字符串/日志/参考实现），不确定就写「待验证实验」而不是猜。
- 遵守仓库约定：文档中文 + 关键英文日志；工作流见 `docs/workflow/README.md`、`docs/workflow/CHECKLIST.md`。

## 3. 交付物 / 回报模板
交付：`docs/m14-video/HEVC8-DESIGN.md`（第 1 节 5 项齐全；可附 `out/tmp/hevc8-notes.md` 之类草稿）。
```
结果：HEVC 8-bit 设计文档已完成（路径）
关键结论（10 行内）：
  - 固件对 HEVC 8-bit 的支持证据/限制（分辨率和 profile/level；是否有 4K 等）
  - Ravelin HFI Gen2 的 HEVC codec id / 需新增 PROP 清单（各带依据）
  - 与 H.264 路径的差异点（文件/函数级）
  - 分阶段实施计划（阶段→改动→测试→验收 PASS 行格式）
  - 测试素材生成方案（ffmpeg/libx265 是否可用、命令）
  - 需要 Operator 上机做的只读实验清单（编号，每条：目的/命令/期望）
风险 / 未决：
```

## 4. 参考速查
| 内容 | 路径 |
|---|---|
| M14 现状/HANDOFF | `docs/m14-video/HANDOFF.md`、`docs/m14-video/PLAN.md`、`docs/STATE-20261227.md` |
| H.264 Gen2 驱动实现 | `kernel/patches-build/extra/0018..0026-*.patch`；内核树 `drivers/media/platform/qcom/venus/{hfi_gen2.c,hfi_gen2.h,hfi_gen2_dec.c,vdec.c,pm_helpers.c,hfi_venus.c}` |
| H.264 多帧测试工具 | `tools/m14-venus-multiframe.c`、`out/tmp/m14-t2-r6/venus-multiframe` |
| 多帧/单帧 PASS 日志 | `docs/m14-video/logs/20261227-2149-multiframe-*`、`20261227-2100-firstframe-*` |
| T3 用户态/浏览器调研 | `docs/workflow/reviews/M14-T3-review.md`、`docs/m14-video/BROWSER-HWDEC.md` |
| 固件 | `firmware/qcom/venus-7.0/venus.mbn`（`strings` 可读）；参考 `out/tmp/m14-fw/refs/` |
| iris Gen2 参考 | `drivers/media/platform/qcom/iris/iris_hfi_gen2_{command,response,packet}.c`、`iris_hfi_gen2_defines.h`、`iris_vdec.c` |
| dragon-q6a 参考 | `out/tmp/ref/dragon-q6a`（WSL `/root/m14-ref/dragon-q6a`；Kodi/iris Gen2） |
| 工作流/验收清单 | `docs/workflow/README.md`、`docs/workflow/CHECKLIST.md` |
