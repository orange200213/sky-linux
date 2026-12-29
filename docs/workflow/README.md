# 工作流总览（Operator + 编码 agent：Codex / Gemini）

本目录放「Operator 与编码 agent 分工协作」的所有文档。当前阶段为 **M15 传感器**。

M15 · [计划](../m15-sensors/PLAN.md) · [T1 探针](reviews/M15-T1-review.md)、[R1 绑定](reviews/M15-T1-r1-review.md)、[R2 附着](reviews/M15-T1-r2-review.md)、[R3 配置读取](reviews/M15-T1-r3-review.md)、[R4 Registry](reviews/M15-T1-r4-review.md)、[R5 干净启动与器件发现](reviews/M15-T1-r5-review.md)、[T2 六面实测](reviews/M15-T2-review.md)、[T3 方向判断与锁定](reviews/M15-T3-review.md) 通过。[T4-A](reviews/M15-T4-A-review.md) BU27030 实机明暗 3/3 通过。[T4-A-R1](reviews/M15-T4-A-r1-review.md) 六字段采样、旧数据回放及负例通过。[T4-B](reviews/M15-T4-B-review.md) QMC630x 20 Hz 三轴与复位验证通过，校准未知。[M15 测试包](../m15-sensors/README.md) 已归档。[T5 Xfce 任务](briefs/M15-T5-desktop-rotation.md) 暂停。下一轮使用 [niri 与 niri-tablet 交接 prompt](../m15-sensors/HANDOFF.md)，先研究迁移与回退。
编码 agent 可以换（前几轮 Codex，T2-r5-r1 起交接 Gemini）——流程、任务包、验收、日志归档不变。

## 角色（不变）
- **Operator（这台机器上的操作 agent）**：唯一能碰手机（`fastboot boot` / SSH / adb）、跑构建
  （`tools/build-sky-debian.sh`）、部署 rootfs、抓 dmesg/pstore、写验收报告、`git commit/push`、
  维护下面的轮次台账。
- **编码 agent（Codex / Gemini / …）**：只写代码与内核补丁（venus 驱动、DTS、工具程序），
  自己做轻量自测（补丁 dry-run、单目录 `-Werror` 编译、测试程序编译）；
  **不碰设备、不 commit/push、不跑全量构建**。

## 目录与文件
| 路径 | 用途 |
|---|---|
| `docs/workflow/README.md` | 本文件：角色、轮次台账、如何交给新 agent |
| `docs/workflow/CODEX-OPERATOR-HANDOFF.md` | 环境红线、硬约束、任务包模板、回报格式（对 Codex/Gemini 通用） |
| `docs/workflow/CHECKLIST.md` | Operator 每轮验收清单（可勾选，后续轮次照用） |
| `docs/workflow/briefs/` | 任务包（每轮一个文件；给 agent 的就是这一个文件，自包含） |
| `docs/workflow/reviews/` | Operator 验收报告（每轮一个，含上机日志摘要与结论） |
| `docs/m14-video/HANDOFF.md` / `PLAN.md` | M14 现状交接 / 调研计划 |
| `docs/m14-video/logs/` | 全量上机日志（dmesg、pstore console、测试程序输出） |
| `kernel/patches-build/extra/0018..0023-*.patch` | M14 目前的内核补丁（0018–0023） |
| `tools/m14-venus-first-frame.c`、`out/tmp/m14-t2-r5/venus-first-frame` | 首帧测试程序源码/预编译 |
| `out/tmp/ref/dragon-q6a`（WSL `/root/m14-ref/dragon-q6a`） | QCS6490/iris/HFI Gen2 参考仓库 |

## M14 轮次台账（后续检查看这里）
| 轮次 | 任务包 | 编码 | 补丁 | 验收报告 | 结果 |
|---|---|---|---|---|---|
| T1 | `briefs/M14-T1-kernel-media-venus-config-gdsc.md` | Codex | （仅 `tools/build-sky.sh`，无补丁） | `reviews/M14-T1-review.md` | ✅ 通过（媒体/venus Kconfig 生效；GDSC 无需 dtsi 补丁，gcc 驱动已注册两个 genpd） |
| T2 | `briefs/M14-T2-venus-sm4450-res-dts-vidc.md` | Codex | `0018` + DTS + build-sky-debian | `reviews/M14-T2-review.md` | ⚠️ 部分：能编译/DT 解析，probe `-110`（HFI 初始化超时） |
| T2-r1 | `briefs/M14-T2-r1-venus-hfi-init-timeout.md` | Codex | `0019`（trace） | `reviews/M14-T2-r1-review.md` | ✅ 诊断：固件跑起来但回 64B `pkt_type=0` 消息；固件只读走 SYS_INIT |
| T2-r2 | `briefs/M14-T2-r2-venus-unknown-msg-and-smmu-fault.md` | Codex | `0020`（trace） | `reviews/M14-T2-r2-review.md` | ✅ 确认 **HFI Gen2**（回 `HFI_SYS_ERROR_FATAL 0x05000003`）；SMMU fault 归 MDSS |
| T2-r3 | `briefs/M14-T2-r3-venus-hfi-gen2.md` | Codex | `0021`（Gen2 后端） | `reviews/M14-T2-r3-review.md` | ⚠️ Gen2 命令全被消费，但回 4×28B 错误短包 → 解析 `-EBADMSG` |
| T2-r4 | `briefs/M14-T2-r4-venus-gen2-short-response.md` | Codex | `0022` | `reviews/M14-T2-r4-review.md` | ✅ 通过：**SFR_ADDR 加 LX 位**（`0xdfbff001`）→ 固件回标准 Gen2 应答；probe 全通；`/dev/video0`(enc)/`/dev/video1`(dec) 注册 |
| T2-r5 | `briefs/M14-T2-r5-venus-gen2-session-decode.md` | Codex | `0023` + `tools/m14-venus-first-frame.c` | `reviews/M14-T2-r5-review.md` | ❌ 未通过：V4L2/QBUF 过、固件回 4 条应答后**无 SOURCE_CHANGE** 且**内核硬挂死**（无 panic；console 已用 pstore 抓到） |
| **T2-r5-r1** | `briefs/M14-T2-r5-r1-venus-gen2-decode-hang.md` | **Gemini** | `0024` | `reviews/M14-T2-r5-r1-review.md` | ✅ 通过：**定位+修复挂死+出首帧**（VCODEC0 被提前断电的根因；H.264 8-bit 320×256 硬解 `PASS NV12 differing bytes=0`，不再挂死） |
| **T2-r6** | `briefs/M14-T2-r6-venus-gen2-multiframe-browser-h264.md` | **Gemini** | `0025` + `tools/m14-venus-multiframe.c` + `docs/m14-video/BROWSER-HWDEC.md` + `tools/m14-play-h264.sh` | `reviews/M14-T2-r6-review.md` | ⚠️ 部分通过：打印清理 ✅（默认 0 条 T2r，`trace_probe` 可热开）；**Pass 1 单会话 24 帧 H.264 8-bit 多帧 ✅**（`decoded=24/24 mismatches=0`）；浏览器调研/T3 清单 ✅；但 **Pass 2（第二次 open→decode）失败**（无 PSC，STOP/CLOSE -110，session error/recovery；trace 显示 Pass2 缺 `T2r6 preset`/`resume gen2`）；`eos_ev=0` |
| **T2-r6-r1** | `briefs/M14-T2-r6-r1-venus-gen2-second-session.md` | **Gemini** | `0026` + `tools/m14-venus-multiframe.c` | `reviews/M14-T2-r6-r1-review.md` | ✅ 通过：Pass2 根因（VCODEC0 被驱动在会话间冷复位）修复 —— VCODEC0 电源绑定到 `core_power_v4`；测试程序 EOS 竞态修复（`eos_ev=1`）+ Pass3 冷唤醒。**24 帧 ×3 次（首跑/热复用/3s autosuspend 后冷唤醒）全部位精确 `PASS ... differing bytes=0`**，无挂死、trace 默认静音 |
| **T3** | （Operator 执行：rootfs 加 `v4l-utils ffmpeg libavcodec-extra61 mpv gstreamer1.0-tools/plugins-base/plugins-good/plugins-bad`） | Operator | rootfs T3（22:08）+ `tools/m14-play-h264.sh`（小修） | `reviews/M14-T3-review.md` | ⚠️ 部分通过：rootfs/包/部署 ✅；**GStreamer `v4l2h264dec` 硬解 H.264 8-bit 位精确 PASS（60/60 帧）**；❌ Debian 官方 `ffmpeg h264_v4l2m2m` / `mpv --hwdec=v4l2m2m-copy` 稳定 0 帧（FFmpeg 7.1 v4l2_m2m 对 `G_FMT=-EINVAL`（PSC 前）处理竞态；strace 放慢可完整解码；根因已定位） |
| **T3-r1** | `briefs/M14-T3-r1-ffmpeg-mpv-h264-compat.md` | **Gemini** | `0027` | `reviews/M14-T3-r1-review.md` | ✅ 通过：`G_FMT(CAPTURE)` 等 PSC（≤250 ms）+ capture `STREAMON` 防御等待；**官方 ffmpeg 7.1.6 `h264_v4l2m2m` 位精确 60 帧（640×360 / 1280×720）**、**`mpv --hwdec=v4l2m2m-copy` 正常硬解**、GStreamer 位精确、multiframe 3 pass 回归 OK；trace 默认静音、无挂死 |
| **T4-design** | `briefs/M14-T4-hevc8-design.md` | **Gemini（并行会话，只读设计）** | —（只写 `docs/m14-video/HEVC8-DESIGN.md`） | （设计交付：`docs/m14-video/HEVC8-DESIGN.md`） | ✅ 设计完成（**留档暂缓**）：HEVC 8-bit（固件 fp 1920×1080 上限；Ravelin 2.6 需 PROP_TIER/BIT_DEPTH、5 项内部缓冲；风险 R1=SKU fuse 检查待 E1 实测）；用户态素材/校验法已列。按价值评估转向 VP9（见下） |
| **T4-vp9-design** | `briefs/M14-T4-vp9-design.md` | **Gemini（只读设计）** | —（`docs/m14-video/VP9-DESIGN.md`） | `reviews/M14-T4-vp9-design-review.md` | ✅ 设计通过：固件 VP9 完整（无 SKU fuse 串；1080p 上限；仅 Profile 0 8-bit）；PROP_CODEC=5、change_vp9[] 6 项、PROP_BIT_DEPTH=0x0300010f；**VP9 不发 COMV/NON_COMV**（PERSIST 9,268,992 B 内置，只需 PERSIST+BIN+LINE，1080p ~21 MiB）；仅改 vdec.c/vdec_ctrls.c/hfi_gen2_dec.c。E0 基线已跑（libvpx-vp9 ✓、rpi vp9_v4l2m2m ✓、gst 无 v4l2vp9dec、v4l2test 仅 H264） |
| **T5-vp9-s1** | `briefs/M14-T5-vp9-s1.md` | **Gemini** | `0028` + `tools/m14-venus-vp9.c` | `reviews/M14-T5-vp9-s1-review.md` | ✅ 通过：VP9 Profile 0 单帧硬解位精确（`PASS codec=vp9 res=320x256 frames=1/1 pass=1/1 sha256_match=1/1`）；`v4l2test` 见 `H264 VP90`、`vp9_profile` 仅 0；`T2r5 OPEN VP9`/`SCRATCH_VP9 persist=9268992 bin=5652480 line=80128`/`PSC min=11 prof=0 lvl=8 bd=0x80008`/`DPB count=11`、0 error；trace off 0 条 T2r；H.264 回归全 PASS | 
| **T5-vp9-s2** | `briefs/M14-T5-vp9-s2.md` | **Gemini** | `0029` + `tools/m14-venus-vp9.c` + `tools/m14-vp9-pack-superframe.py` | `reviews/M14-T5-vp9-s2-review.md` | ✅ 通过：I+P 24 帧、320×256/640×360 真实 SEF 60 帧均 3-pass 位精确；Annex-B 合成双可见子帧流单 ETB→多 FBD 实测通过（44 ETB / 60 可见帧，16 个双可见 superframe）；P2 拒绝后 P0 恢复、H.264 回归全 PASS。下一步 VP9 阶段 3。 |
| **T5-vp9-s3** | `briefs/M14-T5-vp9-s3.md` | **Gemini（代码审查/工具准备）** | `tools/m14-vp9-firefox-test.html` | `reviews/M14-T5-vp9-s3-review.md` | ⚠️ 未通过：720p/1080p 有效 SEF 素材在 HFI START 返回 session error，直接工具未收到 SOURCE_CHANGE；rpi/system FFmpeg 0 帧；Firefox 尝试 V4L2/DRM_PRIME 后软解回退，mpv 也回退。640×360恢复与H.264回归PASS。需把 trace/log 交回 Gemini 定位。 |
| **T5-vp9-s3-r1** | [r1](briefs/M14-T5-vp9-s3-r1.md) | Gemini | 0030 + venus-vp9 | [验收](reviews/M14-T5-vp9-s3-r1-review.md) | 诊断通过，待 [r2](briefs/M14-T5-vp9-s3-r2.md) |
| **T5-vp9-s3-r2** | [r2](briefs/M14-T5-vp9-s3-r2.md) | Gemini | 0031 | [验收](reviews/M14-T5-vp9-s3-r2-review.md) | 直接硬解通过，待 [r3](briefs/M14-T5-vp9-s3-r3.md) |
| **T5-vp9-s3-r3** | [r3](briefs/M14-T5-vp9-s3-r3.md) | Gemini + Operator | rpi-FFmpeg | [验收](reviews/M14-T5-vp9-s3-r3-review.md) | Firefox 通过，[系统库后续](briefs/M14-T5-vp9-s3-r4.md) |
| **T5-vp9-s3-r4** | [r4](briefs/M14-T5-vp9-s3-r4.md) | Gemini + Operator | 0032 + m14-nv12-compare.py | [验收](reviews/M14-T5-vp9-s3-r4-review.md) | ✅ 系统 FFmpeg、mpv、Firefox 和 H.264 回归通过 |
| **T4-rpi-ffmpeg** | （Operator 执行：rpi-ffmpeg 7.1.6 交叉编译 + Firefox 包装/desktop + 烘焙 rootfs） | Operator | `tools/rpi-ffmpeg-sky-dims.patch`、`tools/build-rpi-ffmpeg.sh`、`rootfs/debian/usr/local/bin/{firefox-venus,sky-audio-speaker}`、`tools/build-sky-debian.sh`（rootfs 709 MB / boot 49a06e07） | `reviews/M14-T4-rpi-ffmpeg-review.md` | ✅ 通过：**Firefox 经 V4L2-M2M/DRM_PRIME 使用 venus 硬解 H.264 8-bit**（`V4L2 Got one frame output`、截图画面正确、RDD CPU ~8%），rootfs 已烘焙并上机验证；顺带默认音频输出自动切 Speaker |

（提交记录：每轮验收+/补丁 都在 `git log` 里；例如 T2-r4 = `71c7b23`，T2-r5 = `dd5898e`。）

## 当前进展一句话
venus Gen2 probe 已通（`/dev/video0/1` 出现，codecs=5）；**H.264 8-bit 全链路已稳定**（多帧/多会话热复用+冷唤醒、FFmpeg、mpv、GStreamer、Firefox DRM_PRIME）。VP9 阶段 1–2 已通过，包含 SEF 和单 ETB→多 FBD。Firefox VP9 Profile 0 本地 720p/1080p 硬解通过，各 60/60、零丢帧。私有 rpi 库修复空 CAPTURE 与首包 extradata。VP9 S3-r4 通过。#93（0032）上系统 FFmpeg、mpv 指定 v4l2m2m-copy、私有 rpi-FFmpeg 均与 720p/1080p 参考各 60/60 帧一致，Firefox 两组均零丢帧。S3 本地矩阵通过。

## 把任务交给新的编码 agent（每次照做）
1. 看 `docs/workflow/README.md`（本文件台账）+ `docs/m14-video/HANDOFF.md` 了解状态；
2. 选/写任务包：`docs/workflow/briefs/<轮次>.md` —— **必须是自包含的**（新 agent 没有之前的对话：
   把背景、已验收事实、失败现场原文、约束红线、自测命令、Operator 验收方式、回报模板全写进去）；
   新 agent 只要读这一个文件就能开工（内部会指向 `CODEX-OPERATOR-HANDOFF.md`/`CHECKLIST.md`/参考代码）。
3. 把任务包给 agent（Gemini / Codex，按你手上的入口），要求它按模板回报、不 commit/push。
4. 收到回报后，Operator 按 `CHECKLIST.md` 走一遍：审 diff → 构建 → 上机 → 抓日志/（若崩溃）pstore →
   写 `reviews/<轮次>-review.md` → 更新本台账 → 提交推送 → 如有下一轮，写新的 brief。

## 换 agent 时的注意点（Gemini）
- Gemini 与 Codex 的能力边界按「编码 agent」通用假设：可能不能访问本机 WSL 的文件系统/缓存树 ——
  如果是这样，让它在**仓库内**工作（`D:\redmi125g`：`dts/`、`kernel/patches-build/extra/`、`tools/`、
  `docs/`），补丁与源码拿得到；缓存树里的编译/dry-run 自测由 Operator 代跑（回报里注明即可）。
- 任务包里已经写了「Operator 会怎么验收」，让它照着自查（修补丁后 dry-run、venus `-Werror` 编译）。
- 任何新 agent 都不需要、也不应该重复前面 6 轮走过的排查；`docs/workflow/reviews/` 里已有结论
  （HFI Gen2、LX 位、SMMU 归 MDSS、pstore 抓取流程等）。
