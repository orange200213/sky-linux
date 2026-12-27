# M14-T2-r6（接手：Gemini）— 多帧 H.264 8-bit 连续解码 + 调试打印清理 + 浏览器硬解路径调研

> **自包含任务包**（新接手无需读旧对话）。角色：**你 = 写内核驱动补丁 / 测试程序 / 调研文档**；
> **Operator = 唯一能碰设备、跑构建、上机、抓日志、改 rootfs、commit/push 的人**。你不碰设备、不 commit/push。
> 上一轮（T2-r5-r1，Gemini 0024）已验收通过：H.264 8-bit 单帧硬解 PASS。

## 0. 本轮小目标（用户定的）
1. **多帧 H.264 8-bit 连续解码**：同一会话里连续解多帧、多次 QBUF/DQBUF、capture 帧回收再用、EOS/DRAIN、
   STOP/CLOSE、重复 open/close；测试程序每帧校验、不挂死、不漏/不重。
2. **清理临时调试打印**（T2r1/T2r2/T2r5/T2r6）：见 §3（与浏览器卡顿直接相关）。
3. **浏览器（Firefox/Chrome）硬解 H.264 8-bit 路径**：调研 + 给出可执行方案/脚本/包清单（§4）。
   本轮**先不管** HEVC / VP9 / H.264 10-bit / 编码。

## 1. 已验收现状（2026-12-27，勿重复踩坑）
- 设备：Xiaomi Redmi 12 5G「sky」SM4450；仓库 `D:\redmi125g`（WSL `/mnt/d/redmi125g`）；
  内核缓存树 `/root/sky-build/linux-7.3-2d2255712702`（**只增量，不许 clean/删**）。
- 补丁 `kernel/patches-build/extra/0018..0024-*.patch` 已上机生效：
  - venus 驱动 = AR50-Lite 寄存器层 + **HFI Gen2** 后端（固件 `qcom/venus-7.0/venus.mbn`，
    `video-firmware.2.6-466e8c…`）；`SFR_ADDR` 必须带 `VIDEO_ARCH_LX=1`（`0xdfbff001`，0022）；
  - probe 通过：`hfi_core_init=0`、`firmware_check=0`、`codecs=5`、`dec=0x6002 enc=0x2002`；
    `/dev/video0`=`qcom-venus-encoder`、`/dev/video1`=`qcom-venus-decoder`；
  - 0024（Gemini 上轮）：修 VCODEC0 被提前断电导致「无 SOURCE_CHANGE + close 时 MMIO 硬挂死」的根因
    （Gen2 会话期间保持 VCODEC0 上电；清 0xb0080[1:0] preset；resume 重发 GEN2_DEBUG/GEN2_POWER；
    `venus_pm_acquire_core()` 提前到 session_init 前）。
- **单帧 H.264 8-bit PASS**（`tools/m14-venus-first-frame.c`，320×256 Constrained Baseline，1191 B SPS/PPS/IDR）：
  ```
  OUTPUT H264 / CAPTURE NV12 / STREAMON OUTPUT 1191 B
  SOURCE_CHANGE NV12 320x256 stride=384
  CAPTURE index=0 used=147456
  PASS NV12 320x256 differing bytes=0   RC=0
  ```
  详见 `docs/workflow/reviews/M14-T2-r5-r1-review.md`、日志 `docs/m14-video/logs/20261227-2100-firstframe-*.txt`。
- 测试程序/预编译：`tools/m14-venus-first-frame.c`、`out/tmp/m14-t2-r5/venus-first-frame`（ARM64 静态）。
- rootfs 现状：**没有** `ffmpeg`/`v4l-utils`/`gstreamer`/`mpv`/`libva` 等视频工具（WSL 主机也没 ffmpeg）；
  要装包需 Operator 改 rootfs 的包列表重打（mmdebstrap ~14 分钟）→ 本轮你只要给**包清单 + 脚本/方案**，由 Operator T3 执行。
- 设备 RAM 只有 **1157 MB**（+ zram swap 1156 MB），Firefox 多进程容易吃紧。
- **Firefox 卡顿排查结论（已写入 `docs/m14-video/HANDOFF.md` 附录）**：卡顿不是 venus 解码导致
  （`/dev/video0/1` 无人占用、venus runtime suspended、无 OOM、无 GPU/IOMMU fault），
  但 Firefox 启动时（疑似 libwebrtc 枚举 V4L2 摄像头）会 open/close `/dev/video1` 两次 →
  每次触发 venus runtime resume + **T2r6 FWDBG 刷屏**（dmesg 抓到 `venus_flush_debug_queue: 197 callbacks suppressed`），
  而 bootargs 是 `loglevel=7 ignore_loglevel` → 全打 console(tty0/fbcon)+journald → 卡顿放大器。
  Firefox 自身证据（`/home/sky/.xsession-errors`）：`Calling WaitFlushedEvent::Run: is delayed: 10094`、
  `RemoveRenderer::Run: is delayed: 7123`、`Couldn't sanitize GL_RENDERER "FD613"`、
  `GL_EXT_shader_texture_lod unsupported`、`no decoder found for audio/mp4a-latm`（rootfs 没 ffmpeg/AAC）。
- 参考仓库：`MarcHT91/dragon-q6a`（Radxa Q6A/QCS6490，7.3.1 内核，主线 iris + HFI Gen2 固件，Kodi +
  rpi-ffmpeg v4l2_m2m + DRM PRIME 硬解）本地副本 `out/tmp/ref/dragon-q6a`（WSL `/root/m14-ref/dragon-q6a`）。

## 2. 任务 1：多帧 H.264 8-bit 连续解码（驱动 + 测试程序）
### 驱动侧（`drivers/media/platform/qcom/venus/`，新补丁 `0025-*.patch` 或扩 0024）
- 让 Gen2 会话支持**多帧/流式**：
  - 输入侧：多次 `QBUF`（逐帧或一批）、buffer 用完后能回收再利用（DQBUF 后再 QBUF）；
  - 输出（capture）侧：多个 CAPTURE buffer 循环（DQBUF → 用户处理 → 重新 QBUF 再被固件使用），
    `HFI_CMD_SESSION_EMPTY_BUFFER`/buffer done 事件（type=2 的 DONE，见 0024 日志）按 index 正确回收；
  - `SOURCE_CHANGE` 只发生一次（首帧），后续帧直接 CAPTURE done；
  - DRAIN/EOS 行为、`STREAMOFF`（当前会结束固件会话）、`close()` 后再 open 一次同样的解码（可重入）；
  - 现有 0023/0024 的日志已显示 pkt type `0x1000009`(buffer done) / `0x100000c`(PSC) / `0x1000007` 等，
    按 iris Gen2 定义核对每一步含义，再补缺失的命令/处理（如 ref buffer、EOS/stream end、flush）。
- 健壮性：buffer index 越界、过期会话、未知 pkt 不崩；无挂死、无内存泄漏（多次 open/close 后 `kfree`/dma 平衡）。

### 测试程序（`tools/`）
- 在 `tools/m14-venus-first-frame.c` 上扩展或新增 `tools/m14-venus-multiframe.c`：
  - 内嵌（或读取文件）一段**多帧 H.264 8-bit**（Constrained Baseline，建议 320×256 或 640×360，≥10 帧，含 P 帧、
    无 B 帧；可带/不带 AUD/SPS/PPS 重复）。可在你自己的开发环境用 ffmpeg 生成后转 C 数组（x264 baseline，
    `-profile:v baseline -pix_fmt yuv420p -bf 0`）；参考 NV12 帧也可在同环境软解生成后算校验值内嵌。
  - 流程：OUTPUT/CAPTURE 协商 → STREAMON OUTPUT → （按需 CAPTURE STREAMON）→ 连续喂所有帧 + CAPTURE buffer
    循环 → 收齐 N 个 CAPTURE 帧（记录 index/used/flags）→ DRAIN/EOS → STOP/CLOSE；
    然后**再重复一次** open→setup→decode→close（验证可重入/不泄漏）。
  - 校验：帧数 == N、每帧逐字节（或 FNV/SHA 哈希）与参考一致（忽略 stride 填充）、无超时；
    程序打印 `PASS multiframe N frames differing bytes=0` 之类明确行。
  - 参考实现代码风格照旧（静态 aarch64 编译：`aarch64-linux-gnu-gcc -O2 -static`），输出到
    `out/tmp/m14-t2-r6/venus-multiframe`。

## 3. 任务 2：清理临时调试打印（必做，与 Firefox 卡顿相关）
- 把 `T2r1`/`T2r2`/`T2r5`/`T2r6` 的 `dev_info` **全部降级为 `dev_dbg` 或统一挂到 `trace_probe` 模块参数下**
  （`trace_probe=false` 默认：不打印任何逐包/逐帧/FWDBG 日志）；保留：
  - 错误路径 `dev_err`/`dev_warn`（限速即可，**别把错误也静音**）；
  - probe 摘要 1–2 行（也可只 `trace_probe` 下打印）；
  - `trace_probe=1` 时才输出调试 trace（`/sys/module/.../parameters/trace_probe` 或 kernel cmdline
    `qcom_venus.trace_probe=1`？模块参数名以你实现为准，在文档里写清）。
- `venus_flush_debug_queue` 的固件 FWDBG 打印：只在 `trace_probe` 时输出；并检查它的限速/边界。
- 在 `vdec_open` 加一条低限速（或 trace 下）的 `dev_dbg`，带 `current->comm`/`current->pid`，便于以后确认
  是谁在 open `/dev/video1`（Firefox 探测 / PipeWire 等）。
- 验收：正常解码时 dmesg 无 `T2r` 刷屏；仅打开/关闭 `/dev/video1`（不进解码）也只触发必要的最少信息。

## 4. 任务 3：浏览器（Firefox/Chrome）硬解 H.264 8-bit 路径（调研 + 方案/脚本）
**已知前提**（请核实并作为设计输入）：
- Firefox（Debian firefox-esr）在 Linux 用 FFmpeg 做解码 + **VA-API** 硬件加速（about:config
  `media.ffmpeg.vaapi.enabled` 等）；Chromium 在 Linux 也是 **VA-API**（`--enable-features=VaapiVideoDecoder` 等）。
- 我们的 venus 驱动是 **V4L2 stateful m2m**（`/dev/video1`，`V4L2_CAP_VIDEO_M2M_MPLANE`），**不是** stateless
  request API（所以 `libva-v4l2-request` 这类 stateless VA 驱动不适用）。
- FFmpeg 上游有 `h264_v4l2m2m` 解码器（stateful m2m，无 DRM_PRIME 输出互操作）；rpi-ffmpeg（jc-kynesim/rpi-ffmpeg）
  给 v4l2_m2m 加了 DRM PRIME（dragon-q6a 用它在 Kodi 上硬解）。
**要做的**：
1. 核实当前 rootfs 的浏览器依赖与能力（可以让 Operator 跑命令，或在你的环境查 Debian 包信息）：
   - Debian trixie arm64 `firefox-esr` / `chromium` 是否链接系统 ffmpeg（`ldd`/`dpkg -s` 依赖）；
   - Firefox/Chromium 在 Linux 上有没有 V4L2 m2m 直接路径（大概率没有，请给依据）；
   - 系统里有没有在 V4L2 m2m 之上做 VA-API 的现成驱动/方案（如某 libva 驱动/hybris 之类）；
2. 给出**最小可落地的 H.264 8-bit 硬解播放验证路径**（优先保证能有程序用 venus 解码播视频）：
   - 候选：系统 `ffmpeg` 的 `h264_v4l2m2m`（检查 Debian 包是否编了它：`ffmpeg -decoders | grep v4l2m2m`）；
     GStreamer `gstreamer1.0-plugins-bad` 的 `v4l2h264dec`（stateful）；mpv（`--hwdec=v4l2m2m` 是否支持？查）；
     rpi-ffmpeg（v4l2m2m + DRM PRIME，dragon-q6a 的做法）；Kodi（dragon-q6a 用）；
   - 每个候选给出：需要装的 Debian 包（精确包名）、启动命令/配置、预期输出（例如 `ffmpeg -hwaccel v4l2m2m
     -c:v h264_v4l2m2m -i test.h264 -f null -` 或 `ffplay`/`mpv` 命令）、如何确认走的是 `/dev/video1` 硬解
     （dmesg `T2r5`/trace_open、CPU 占用、`/dev/video1` 被占用、`v4l2-ctl --list-devices` 等）；
   - 生成测试视频/码流的脚本（H.264 8-bit，如 640×360/1280×720，多帧；用 ffmpeg x264 baseline 或 dragon-q6a 的
     `kodi-iris/tests/gen-media.sh`）。
3. 明确回答：**要让 Firefox/Chromium 自己用 venus 硬解 H.264 8-bit，缺什么？**
   - 如果缺 VA-API→V4L2 m2m 桥：说明最小实现是什么（写一个 libva driver 把 VAAPI 调用翻译到 V4L2 m2m？
     工作量/可行性）、或者能否通过 Firefox/Chromium 已有选项/补丁用 ffmpeg 的 v4l2m2m（如 Firefox 的
     `media.ffmpeg.*`、Chromium 的 GStreamer/VA 选项）；给结论 + 依据（引用源码/文档/包信息）。
4. 交付给 Operator 的 T3 清单：rootfs 要加的包（`v4l-utils`、`ffmpeg`、`gstreamer1.0-tools`、
   `gstreamer1.0-plugins-bad`、`gstreamer1.0-plugins-base`、`mpv`、`libva-*`、`ffmpeg` 等按需）、
   安装后要跑的命令/脚本、预期结果。脚本可放 `tools/m14-play-*.sh`（放仓库里）。

## 5. 约束 / 红线
- 不碰设备、不 commit/push、不跑全量构建；缓存树 `/root/sky-build/linux-7.3-2d2255712702` 只增量。
- 补丁放 `kernel/patches-build/extra/`，编号 **0025** 起（或扩 0024，但需对当前含 0018..0024 的树
  `patch -p1 --dry-run --forward --fuzz=0` 过）；venus 子目录 `KCFLAGS=-Werror` 编译过。
- 只改 `drivers/media/platform/qcom/venus/*`、`tools/*`、`docs/*`；不改 DTS/固件/构建脚本/顶层 patches
  （确需先说明）。不动坏旧平台 HFI 1xx/4xx 与现有 probe/单帧功能。
- 不修改 rootfs/系统包（Operator 做）；调研结论要附依据（命令输出/文件/版本），不要拍脑袋。
- 若改了测试程序：`aarch64-linux-gnu-gcc -O2 -static -o out/tmp/m14-t2-r6/venus-multiframe tools/....c`，
  确认产物是 AArch64。

## 6. 自测（Codex/Gemini 可做，不需设备）
```bash
cd /root/sky-build/linux-7.3-2d2255712702
patch -p1 --dry-run --forward --fuzz=0 < /mnt/d/redmi125g/kernel/patches-build/extra/0025-xxx.patch
make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- KCFLAGS=-Werror drivers/media/platform/qcom/venus/ 2>&1 | tail -20
aarch64-linux-gnu-gcc -O2 -static -Wall -Wextra -o /mnt/d/redmi125g/out/tmp/m14-t2-r6/venus-multiframe \
    /mnt/d/redmi125g/tools/m14-venus-multiframe.c
file /mnt/d/redmi125g/out/tmp/m14-t2-r6/venus-multiframe   # 应为 AArch64
```
（Operator 会跑 `bash /mnt/d/redmi125g/tools/build-sky-debian.sh --authorized-key
/mnt/c/Users/orange/.ssh/id_ed25519.pub --initramfs-only --boot-image`，~1–2 分钟。）

## 7. Operator 验收（照 `docs/workflow/CHECKLIST.md`）
- 审 diff / 补丁 dry-run → 构建 → `fastboot boot` → 上机（WiFi/BT/触摸/显示/probe/单帧回归）→
  上传并跑多帧测试 → 抓 dmesg（此时应 **无 T2r 刷屏**，只有错误/必要信息）→ 看
  `PASS multiframe ... differing bytes=0` 与二次 open/close 正常 → 无挂死。
- 若挂死：崩溃后**不进 Android** → 手动 fastboot → `fastboot boot` → 读
  `/var/lib/systemd/pstore/console-ramoops-0`。
- 浏览器/播放路径：本轮验收你的**调研结论 + 包清单 + 脚本**；T3 由 Operator 重打 rootfs 后实测。
- 判定：多帧 PASS + 打印清理达标 = 本轮通过；浏览器路径以「结论明确、可执行、依据充分」为准。

## 8. 交付物 & 回报模板
交付物：
- 内核补丁 `kernel/patches-build/extra/0025-*.patch`（多帧 + 打印清理，可合并在一个补丁）；
- 测试程序 `tools/m14-venus-multiframe.c`（或扩展 `m14-venus-first-frame.c`）+ 预编译
  `out/tmp/m14-t2-r6/venus-multiframe`；
- 浏览器/播放路径调研与 T3 清单（写入 `docs/m14-video/BROWSER-HWDEC.md` 或回报里，脚本放 `tools/`）。

回报模板：
```
结果：多帧（通过/部分/失败）+ 打印清理（完成/未）+ 浏览器调研（结论一句话）
改动文件：
  - A/M kernel/patches-build/extra/0025-xxx.patch（说明）
  - A/M tools/m14-venus-multiframe.c（+ out/tmp/m14-t2-r6/venus-multiframe）
  - A docs/m14-video/BROWSER-HWDEC.md（或回报内）
关键实现/发现：
  - 多帧：驱动改了什么（buffer 循环/EOS/flush/可重入…），逐条命令含义（0x1000009/0x100000c/...）
  - 打印清理：trace_probe 怎么开、默认保底输出有哪些
  - 浏览器：Firefox/Chromium 是否用系统 ffmpeg、有没有 v4l2m2m 路径、VA-API 桥缺什么、
    推荐最小可行路径（命令/包）、T3 包清单
自测：
  - patch dry-run / venus -Werror / 测试程序编译 结果
需要 Operator 上机验证的点：
  - 期望 dmesg 关键字 / 期望程序输出（PASS 行格式）
  - T3 需要 Operator 装的包
风险 / 未决：
  - ...
```

## 9. 参考速查
| 内容 | 路径 |
|---|---|
| 上轮验收（单帧 PASS） | `docs/workflow/reviews/M14-T2-r5-r1-review.md` |
| 更早轮次/挂死分析 | `docs/workflow/reviews/M14-T2-r5-review.md`、`M14-T2-r4-review.md` … |
| M14 现状 + Firefox 附录 | `docs/m14-video/HANDOFF.md`、`docs/m14-video/PLAN.md` |
| 日志 | `docs/m14-video/logs/`（`20261227-2100-firstframe-*` 单帧 PASS、`20261227-1810-console-ramoops-crashed-boot.txt` 旧挂死） |
| 现有测试程序 | `tools/m14-venus-first-frame.c`、`out/tmp/m14-t2-r5/venus-first-frame` |
| 现有补丁 | `kernel/patches-build/extra/0018..0024-*.patch` |
| 树内 iris Gen2 参考 | `drivers/media/platform/qcom/iris/iris_hfi_gen2*` |
| dragon-q6a 参考 | `out/tmp/ref/dragon-q6a`（`kodi-iris/README.md`、`kodi-iris/patches/0001..0006`、`kodi-iris/tests/gen-media.sh`） |
| 工作流/验收清单 | `docs/workflow/README.md`、`docs/workflow/CHECKLIST.md` |
