# M14-T2-r5-r1（接手：Gemini）— venus Gen2 H.264 首帧：无 SOURCE_CHANGE + 内核挂死

> **这份文件是自包含的任务包**：你不必看之前的对话。所有必要背景、现场、约束、验收标准都在下面。
> 角色：**你 = 写内核代码（驱动/补丁）**；**Operator（另一个 agent/人） = 唯一能操作手机、
> 构建内核、刷 boot、部署 rootfs、抓日志、commit/push 的人**。你不碰设备、不 commit/push、不跑全量构建。
> 上一手是 Codex（做了补丁 0018–0023）；本轮是 T2-r5 的第一次返工（r5-r1）。

## 1. 一分钟背景（现在做到哪了）
- 设备：Xiaomi Redmi 12 5G「sky」SM4450；仓库 `D:\redmi125g`（WSL 里 `/mnt/d/redmi125g`）。
- M14 = 视频硬解（Qualcomm **Venus** 视频核）。SM4450 的 vidc 是 **AR50-Lite**（V6 寄存器模型），
  固件 `qcom/venus-7.0/venus.mbn`（来自 Android `/vendor/firmware/venus_v7.mbn`，
  内嵌版本 `video-firmware.2.6-466e8c…`），**说 HFI Gen2 协议**（与主线 iris 同族，不是 venus 旧的
  HFI 1xx/4xx）。
- **已完成（全部上机验收过）**：venus 驱动扩展为「AR50-Lite 寄存器层 + Gen2 协议后端」，probe 完整通过：
  `hfi_core_init=0`、`firmware_check=0`、`codecs=5`、`dec=0x6002 enc=0x2002`、PC_PREP/电源折叠 OK；
  注册出 `/dev/video0`（`qcom-venus-encoder`）与 `/dev/video1`（`qcom-venus-decoder`）。
  - 关键坑：固件 SFR_ADDR 必须带 **`VIDEO_ARCH_LX=1`** 位（`0xdfbff001`），否则固件回的是协议错误短包
    （0022 修好）。
  - 补丁都在 `kernel/patches-build/extra/`：`0018`（sm4450_res + DTS `video-codec@aa00000`）、
    `0019`/`0020`（诊断）、`0021`（Gen2 后端 `hfi_gen2.c/h`）、`0022`（LX 位 + 短应答/错误）、
    `0023`（**Gen2 H.264 解码会话**：session open/属性/内部缓冲/START/QBUF/PSC/DRAIN/CLOSE，
    新增 `hfi_gen2_dec.c`，改 `vdec.c`/`vdec_ctrls.c`/`hfi_venus.c`/`hfi.c`/`core.c`/`core.h`/
    `pm_helpers.c`/`helpers.c`/`Makefile`、`hfi_gen2.h`）。
  - 测试程序：`tools/m14-venus-first-frame.c`（最小 V4L2 m2m 解码：内嵌 320×256 H.264 Constrained
    Baseline 彩条 SPS/PPS/IDR + FFmpeg 软解 NV12 参考帧，逐字节比对 122880 字节），
    预编译 ARM64 二进制在 `out/tmp/m14-t2-r5/venus-first-frame`。
- 更全的现状：`docs/m14-video/HANDOFF.md`；调研/计划：`docs/m14-video/PLAN.md`；
  每轮验收记录：`docs/workflow/reviews/M14-T2*-review.md`；全量日志：`docs/m14-video/logs/`。

## 2. 本轮要解决的两个问题（T2-r5 上机结果：❌）

### 2a. 固件没有发 SOURCE_CHANGE（PSC）事件
测试程序 stdout（设备上 `/tmp/venus-first-frame /dev/video1`）：
```
driver=qcom-venus card=Qualcomm Venus video decoder
OUTPUT H264
CAPTURE NV12
OUTPUT allocated 4 buffers, 491520 bytes each
STREAMON OUTPUT, 1191 bytes Annex B SPS/PPS/IDR
poll revents=0
FAIL waiting for SOURCE_CHANGE
```
### 2b. 紧接着内核硬挂死（没有 panic 输出）
崩溃前内核 console 末尾（`docs/m14-video/logs/20261227-1810-console-ramoops-crashed-boot.txt`，
57 KB，从 pstore 抓到的完整上次启动 console；崩溃后**没有任何** panic/Oops/BUG 行）：
```
[50.438249] qcom-venus aa00000.video-codec: T2r5 OPEN sid=40000001 AVC 320x256
[50.438304] ... T2r5 tx sid=40000001 id=8  op=0x1000003 port=0 ret=0
[50.438324] ... T2r5 tx sid=40000001 id=9  op=0x3000100 port=0 ret=0
[50.438342] ... T2r5 tx sid=40000001 id=10 op=0x3000102 port=0 ret=0
[50.438360] ... T2r5 tx sid=40000001 id=11 op=0x3000168 port=1 ret=0
[50.438560] ... T2r5 tx sid=40000001 id=13 op=0x300010a port=0 ret=0
[50.438583] ... T2r5 tx sid=40000001 id=14 op=0x300015b port=1 ret=0
[50.438600] ... T2r5 tx sid=40000001 id=15 op=0x3000123 port=1 ret=0
[50.439361] ... T2r5 tx sid=40000001 id=20 op=0x100000b port=1 ret=0
[50.439384] ... T2r5 tx sid=40000001 id=21 op=0x3000103 port=1 ret=0
[50.439397] ... T2r5 tx sid=40000001 id=22 op=0x3000105 port=1 ret=0
[50.439410] ... T2r5 tx sid=40000001 id=23 op=0x3000120 port=1 ret=0
[50.439423] ... T2r5 tx sid=40000001 id=24 op=0x3000124 port=1 ret=0
[50.439436] ... T2r5 tx sid=40000001 id=25 op=0x3000128 port=1 ret=0
[50.439449] ... T2r5 tx sid=40000001 id=26 op=0x3000107 port=1 ret=0
[50.439462] ... T2r5 tx sid=40000001 id=27 op=0x3000108 port=1 ret=0
[50.439474] ... T2r5 tx sid=40000001 id=28 op=0x3000155 port=1 ret=0
[50.439487] ... T2r5 tx sid=40000001 id=29 op=0x100000b port=1 ret=0
[50.439500] ... T2r5 tx sid=40000001 id=30 op=0x1000005 port=1 ret=0
[50.439510] ... T2r5 START sid=40000001 port=1 scratch=5
[50.439883] ... T2r5 QBUF sid=40000001 type=1 index=0 size=491520 used=1191
[50.439918] ... T2r5 rx sid=40000001 op=0x1000003 port=0 flags=0x1
[50.443367] ... T2r5 rx sid=40000001 op=0x100000b port=1 flags=0x1
[50.443667] ... T2r5 rx sid=40000001 op=0x100000b port=1 flags=0x1
[50.445536] ... T2r5 rx sid=40000001 op=0x1000005 port=1 flags=0x1
<-- console 到此为止（无 printk、无 panic/Oops）
```
- 现象重复两次一致；`dmesg -w` 实时抓取也断在最后一行；SSH/WiFi 全断；`panic=15` 没触发（**是挂死不是 panic**）。
- 没有 `HFI_SYS_ERROR_FATAL`、没有 `-110`、没有 venus 相关 SMMU fault（tx/rx flags 全 `0x1` 成功）。
- 程序在 `FAIL` 后会走清理（`STREAMOFF`/`close`），但 console 里**没有** `T2r5 STOP/CLOSE` 日志。
- 崩溃现场抓取流程（已验证可用）：崩溃 → 手动进 fastboot → `fastboot boot` 回 Linux（**不经 Android**，
  否则 pstore 会被覆盖）→ 读 `/var/lib/systemd/pstore/console-ramoops-0`。Operator 负责这一步。

## 3. 参考（树内 + 已有副本，别联网找）
- **主线 iris 的 Gen2 全协议**（最直接，同源）：
  `drivers/media/platform/qcom/iris/iris_hfi_gen2_command.c`（组包）、`iris_hfi_gen2_response.c`
  （响应/事件解析）、`iris_hfi_gen2_defines.h`（所有 opcode/property/错误码/flags/buffer 类型）、
  `iris_hfi_gen2_packet.h`（`iris_hfi_header`/`iris_hfi_packet`/`iris_hfi_buffer`）、`iris_hfi_queue.c`。
  只借协议层；寄存器/电源继续用 venus 现有 AR50-Lite 层。
- **MarcHT91/dragon-q6a**（Radxa Dragon Q6A / QCS6490 / VPU2.0，7.3.1 内核，主线 iris + HFI Gen2 固件
  `vpu20_p1_gen2_s6.mbn`，Kodi + rpi-ffmpeg v4l2_m2m 硬解）：本地副本
  `D:\redmi125g\out\tmp\ref\dragon-q6a`（WSL `/root/m14-ref/dragon-q6a`）。对解码用户态/Gen1-Gen2 差异
  有参考价值（`kodi-iris/README.md`、`kodi-iris/patches/0001..0006`、`kodi-iris/tests/`）；
  注意它是 VPU2.0 不是 AR50-Lite，别照搬硬件假设。
- 已有补丁与诊断：`kernel/patches-build/extra/0018..0023-*.patch`（T2r1/T2r2/T2r5 打印都在里面；
  `trace_probe` 模块参数控制 probe 逐包 dump，默认关）；日志见 `docs/m14-video/logs/`。

## 4. 本轮任务（按顺序做；先定位再改逻辑）

### A. 定位挂死点（必须给出结论）
1. 在 Gen2 响应处理加打印：
   - `venus_gen2_dec_response()`（以及系统响应路径）里每条消息：header 各字段 + 每个子包
     （type/flags/payload_info/port/packet_id + payload 前若干 dword）；进入/离开每个 handler 各一行
     （例如 `T2r6 rx op=0x1000005 -> handler xxx` / `... done`）。
   - 特别确认 `op=0x1000005`、`0x100000b`、`0x1000003` 在 0023 里分别落到哪个分支（对照 iris Gen2 定义）。
2. 在 `vdec.c` 的 `start_streaming` / `stop_streaming` / `close`（以及 `v4l2_m2m_*` 调用前后）加入口打印
   （`T2r5/T2r6 STOP/CLOSE`），确认程序 FAIL 之后的清理路径是否进入、进入哪一步卡住。
3. 防御性审查（很可能挂死在这里）：
   - 消息/子包长度、`num_packets`、payload 下标：越界读/写、`for` 循环无界（例如按不可信长度循环）；
   - 中断线程（`venus_isr_thread`）上下文里：持什么锁（`core->lock`/`inst->lock`/`hfi_ibs_lock`…），
     里面有没有调用可能睡眠的函数 / 再取别的锁（与 v4l2 ioctl 路径锁序相反）；有没有在 `spin_lock_irqsave`
     区间里做长循环；
   - `struct venus_inst` / buffer 生命周期：响应到达时 inst 是否已释放（use-after-free）、
     `v4l2_m2m_buf_done` / `v4l2_event_queue` / `v4l2_m2m_job_finish` 是否在合法上下文调用；
   - 0x1000005 响应里到达的数据（如 buffer done / error / event）是否会走进某个等待或未初始化指针。
4. 若需要：可以在 `build-sky.sh` 临时开 `CONFIG_SOFTLOCKUP_DETECTOR`/`CONFIG_DETECT_HUNG_TASK` +
   命令行 `softlockup_panic=1 hung_task_panic=1`，让挂死变 panic 并打 backtrace（**这是 Operator 的活，
   在回报里写「需要 Operator 开启」即可，不要自己改构建脚本**）。

### B. 查清为什么没有 SOURCE_CHANGE（PSC）
1. 对照 iris Gen2 / 下游 Ravelin 的 decoder 会话流程，逐条核对 0023 发出的命令/属性/内部缓冲：
   - OPEN（`0x1000003`?）、CODEC/SECURE/HEADER、分辨率/裁剪/工作模式/stride/scanline 等属性、
     内部缓冲 PERSIST/BIN/COMV/NON_COMV/LINE/DPB（count/bytes 日志）、START（port=1 输入 / port=2 输出）、
     QBUF(input) ...
   - 分别确认 `0x100000b`（发了两次）、`0x1000005`、`0x1000003` 在 Gen2 里的真正含义（对照
     `iris_hfi_gen2_defines.h` 的 `HFI_CMD_*`），有没有发错 opcode / 顺序不对 / 漏了必须的命令或属性；
   - 固件要发 PSC（session property changed / source change）通常需要什么前提（比如内部缓冲/capture
     缓冲先 setup、某个属性、或者要等 host 发 `HFI_CMD_SESSION_*`）？我们缺哪一步？
   - 输入的 1191 字节（SPS/PPS/IDR）通过 QBUF 发出后，固件有没有 input buffer done / 错误事件？
     （日志只有 4 条 rx，之后没有任何事件。）
2. 若发现是属性/缓冲配置错误：修正并让 dmesg 能看出每一步应答（成功/失败/错误码）。

### C. 目标结果
- 最小目标：**能定位挂死点**（有明确打印/backtrace 指出卡在哪一行/哪个函数/哪把锁），并且最好已修复
  （不再挂死；程序 FAIL 后能干净退出/返回）。
- 进阶目标：收到 SOURCE_CHANGE → capture 配置 → 出帧，`venus-first-frame` 打印
  `PASS NV12 320x256 differing bytes=0`。
- 本轮做不到出帧也可以，但 dmesg 必须能说明缺哪一步/固件为何不发事件。

## 5. 硬约束（红线）
- **不碰设备**（不跑 adb/fastboot/ssh）；**不 commit/push**；**不跑全量构建**（Operator 做）。
- 内核缓存树：`/root/sky-build/linux-7.3-2d2255712702`（**只增量编译，绝不 clean/删目录**）。
- 新补丁放 `kernel/patches-build/extra/`：编号 **0024** 起（或扩 0023，但要能
  `patch -p1 --dry-run --forward --fuzz=0` 过当前已含 0018..0023 的树）。**不要改顶层
  `kernel/patches-build/*.patch`**（会改 patch_id 触发全量重建）。
- 只动 venus 驱动（`drivers/media/platform/qcom/venus/*`）与（如确需）补丁；**不改 DTS/固件/构建脚本**
  （确需先说明）。**不能改坏旧平台（HFI 1xx/4xx）路径和现有 SM4450 probe**。
- 临时诊断打印继续用 `dev_info`，关键字建议 `T2r5`/`T2r6`；ISR/每条消息路径限速，别 log 风暴；
  回报里写清楚哪些打印是临时的。
- 别改 `tools/m14-venus-first-frame.c` 的判定逻辑来「凑 PASS」；如果测试程序本身有 bug，可以改，
  但要在回报里说明原因。

## 6. 你能自己做的自测（不用设备）
```bash
# 在 WSL debian-trixie 里：
cd /root/sky-build/linux-7.3-2d2255712702
# 1) 补丁 dry-run（对已含 0018..0023 的缓存树；用临时目录/副本测试，别破坏树状态）
patch -p1 --dry-run --forward --fuzz=0 < /mnt/d/redmi125g/kernel/patches-build/extra/0024-xxx.patch
# 2) venus 驱动编译（应用补丁后的树里；别 clean）
make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- KCFLAGS=-Werror drivers/media/platform/qcom/venus/ 2>&1 | tail -20
# 3) 若改测试程序：
aarch64-linux-gnu-gcc -O2 -static -o /mnt/d/redmi125g/out/tmp/m14-t2-r5/venus-first-frame \
    /mnt/d/redmi125g/tools/m14-venus-first-frame.c
```
（Operator 会跑 `bash /mnt/d/redmi125g/tools/build-sky-debian.sh --authorized-key
/mnt/c/Users/orange/.ssh/id_ed25519.pub --initramfs-only --boot-image` 构建 boot 镜像，~1–2 分钟。）

## 7. Operator 会怎么验收（你可以按这个自查）
1. `git status/diff`：只动允许的文件；补丁编号/命名/内容符合约定；dry-run 过。
2. 构建 `--initramfs-only --boot-image` 成功；`fastboot boot` 上机；WiFi/BT/触摸/显示/probe 无回归
   （`/dev/video0/1` 仍在）。
3. 跑 `/tmp/venus-first-frame /dev/video1`（上传自 `out/tmp/m14-t2-r5/venus-first-frame`），
   同时 `dmesg -w` 流式抓日志到主机。
4. 如果挂死：用户手动进 fastboot → Operator `fastboot boot` 回 Linux（不经 Android）→ 读
   `/var/lib/systemd/pstore/console-ramoops-0`（上次崩溃全量 console）；日志存
   `docs/m14-video/logs/<ts>-...txt`、结论写 `docs/workflow/reviews/M14-T2-r5-r1-review.md`。
5. 判定：有明确挂死点证据 → 通过「定位」；不再挂死 + 能干净退出 → 通过「修复」；出现
   `PASS NV12 320x256 differing bytes=0` → 首帧通过。

## 8. 交付物
- 新/改补丁：`kernel/patches-build/extra/0024-*.patch`（或扩 0023——请在回报里说明选了哪种）；
  如改了测试程序：更新 `tools/m14-venus-first-frame.c` 与 `out/tmp/m14-t2-r5/venus-first-frame`。
- 回报文字（下面模板）。

## 9. 回报模板（把这段填好，Operator 会贴进 review）
```
结果：定位成功 / 已修复挂死 / 已出首帧 / 部分（说明）
改动文件：
  - A/M kernel/patches-build/extra/0024-xxx.patch（说明）
  - M tools/m14-venus-first-frame.c（如改）
关键发现：
  - 0x1000003 / 0x100000b / 0x1000005 分别是：...
  - 挂死点：...（文件:函数:行 / 锁 / 上下文），依据：...
  - 为什么没 PSC：...，依据：...
临时打印 / 保留的 debug：
  - ...
自测：
  - patch --dry-run: OK/失败（贴关键行）
  - venus KCFLAGS=-Werror 编译: OK/失败（贴最后 10 行）
  - 测试程序编译（如改）: OK/失败
需要 Operator 上机验证的点：
  - 期望 dmesg 关键字 / 期望程序输出
  - 是否需要 Operator 临时开 SOFTLOCKUP_DETECTOR/hung_task_panic
风险 / 未决：
  - ...
```

## 10. 附：相关文件速查
| 内容 | 路径 |
|---|---|
| M14 现状交接 | `docs/m14-video/HANDOFF.md` |
| 调研/计划 | `docs/m14-video/PLAN.md` |
| 每轮验收 | `docs/workflow/reviews/M14-T2*-review.md` |
| 日志 | `docs/m14-video/logs/`（含 `20261227-1810-console-ramoops-crashed-boot.txt`） |
| 驱动代码（已打补丁后） | `/root/sky-build/linux-7.3-2d2255712702/drivers/media/platform/qcom/venus/`（`hfi_gen2*.c`、`vdec.c`、`hfi_venus.c`…） |
| 补丁 | `kernel/patches-build/extra/0018..0023-*.patch` |
| 测试程序 | `tools/m14-venus-first-frame.c`、`out/tmp/m14-t2-r5/venus-first-frame` |
| 树内 iris Gen2 参考 | `drivers/media/platform/qcom/iris/iris_hfi_gen2*` |
| dragon-q6a 参考 | `out/tmp/ref/dragon-q6a`（WSL `/root/m14-ref/dragon-q6a`） |
| 工作流总说明/验收清单 | `docs/workflow/README.md`、`docs/workflow/CHECKLIST.md` |
