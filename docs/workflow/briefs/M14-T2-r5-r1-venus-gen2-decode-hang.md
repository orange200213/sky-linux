# M14-T2-r5-r1：H.264 会话已能发命令/收 4 条响应，但无 SOURCE_CHANGE 且随后内核挂死

## 目标
1) 找出为什么固件没有发 SOURCE_CHANGE / 帧事件（会话/属性/缓冲配置是否正确、有没有漏命令/属性）；
2) 找出并修掉 `rx op=0x1000005` 之后的**内核硬挂死**（无 panic 输出、SSH/网络全死；重新上电才恢复）。

## 现场（Operator 实测，完整日志见 `docs/workflow/reviews/M14-T2-r5-review.md`、
## `docs/m14-video/logs/20261227-1810-console-ramoops-crashed-boot.txt`）
- 构建/运行成功：`/dev/video1`=qcom-venus-decoder；测试程序（`tools/m14-venus-first-frame.c` 编译的
  `venus-first-frame`）输出：
  ```
  driver=qcom-venus card=Qualcomm Venus video decoder
  OUTPUT H264
  CAPTURE NV12
  OUTPUT allocated 4 buffers, 491520 bytes each
  STREAMON OUTPUT, 1191 bytes Annex B SPS/PPS/IDR
  poll revents=0
  FAIL waiting for SOURCE_CHANGE          <- 没有 SOURCE_CHANGE 事件
  ```
  然后 SSH/WiFi 立刻死掉（整机挂死，`panic=15` 没触发=不是 panic，没有 Oops/BUG 任何一行）。
- 崩溃前 dmesg（pstore console 57 KB 的最后几行；都是在 `50.43x` 秒）：
  ```
  T2r5 OPEN sid=40000001 AVC 320x256
  T2r5 tx ... id=8 op=0x1000003 port=0   (session open?)
  T2r5 tx ... id=9 op=0x3000100 port=0
  T2r5 tx ... id=10 op=0x3000102 port=0
  T2r5 tx ... id=11 op=0x3000168 port=1
  T2r5 tx ... id=13 op=0x300010a port=0
  T2r5 tx ... id=14 op=0x300015b port=1
  T2r5 tx ... id=15 op=0x3000123 port=1
  T2r5 tx ... id=20 op=0x100000b port=1
  T2r5 tx ... id=21..28 (0x3000103,0x3000105,0x3000120,0x3000124,0x3000128,0x3000107,0x3000108,0x3000155) port=1
  T2r5 tx ... id=29 op=0x100000b port=1
  T2r5 tx ... id=30 op=0x1000005 port=1
  T2r5 START sid=40000001 port=1 scratch=5
  T2r5 QBUF sid=40000001 type=1 index=0 size=491520 used=1191
  T2r5 rx sid=40000001 op=0x1000003 port=0 flags=0x1
  T2r5 rx sid=40000001 op=0x100000b port=1 flags=0x1
  T2r5 rx sid=40000001 op=0x100000b port=1 flags=0x1
  T2r5 rx sid=40000001 op=0x1000005 port=1 flags=0x1
  <-- console 到此为止（无 printk，无 panic/Oops）
  ```
  （tx/rx 的 flags 全部 0x1 成功；无 HFI_SYS_ERROR_FATAL、无 -110、无 venus SMMU fault。）
- 重复两次现象一致；`dmesg -w` 实时抓取也在最后一条 `rx op=0x1000005` 后断掉。
- 测试程序在 `FAIL waiting for SOURCE_CHANGE` 之后会走清理（`STREAMOFF` / `close`），
  但 console 里**没有出现 `T2r5 STOP`/`T2r5 CLOSE`** → 挂死可能在：
  (a) `rx op=0x1000005` 对应响应的处理函数里（比如内存损坏/死锁/无限循环）；
  (b) 或程序的清理路径（stop_streaming/close/v4l2_m2m release/venus_shutdown）在打印 `T2r5 STOP` 之前。

## 要做的
1. **加定位打印/自检**（先定位再改逻辑）：
   - 在 Gen2 响应处理里打印每条消息的 header/packet 明细（6 个 dword 已打）以及**进入/离开每个 handler**
     （`T2r5 rx hdr=... -> handler X` / `handler X done`）；特别关注 `op=0x1000005` 的 handler。
   - 在 `vdec.c` 的 `stop_streaming` / `close` / `start_streaming`（含 `v4l2_m2m_*` 调用前后）加打印，
     确认 `T2r5 STOP`/`CLOSE` 是否进入。
   - 对 Gen2 响应解析做防御性检查：消息长度/子包个数/索引边界（防止越界写/无限循环）；
     检查是否有在 spin_lock/irq disabled 区域里等待（mutex/sleep）或反向加锁顺序（venus_isr_thread 持的锁 vs
     v4l2 路径持的锁）。
   - 检查 `0x1000005` 响应是不是错误/事件包而走了异常分支（用 flags/payload 判断；0x1000005 是哪个 op 的应答？
     对照 iris Gen2 定义说明）。
2. **为什么没 SOURCE_CHANGE**（可与 1 并行分析）：
   - 对照下游/iris Gen2 的 decoder 会话流程：session open → set properties（顺序/必填项）→ internal buffer
     (setup? 需要先发 `HFI_CMD_SESSION_BUFFER_SETUP` 之类吗？) → session start → input buffer queue →
     期望 firmware 发 **source change / session property changed** 事件（带分辨率/格式）后 host 再
     set output 格式/capture buffer？
   - 我们现在 QBUF 输入帧后固件只回了 4 条响应（open ack、两个 0x100000b、0x1000005），**没有输入 buffer done、
     没有 PSC 事件**——是缺属性/缺 internal buffer/start 顺序问题，还是固件在等 host 发某个控制命令？
   - 注意 0x100000b 是哪个命令（session buffer setup?）——请按 iris Gen2/下游定义核对用对没有。
   - 测试程序只给了 1 帧（1191 B SPS/PPS/IDR），如果固件要等 EOS/更多帧才回事件，也请确认 host 是否发了
     EOS/stream end 或是否应在 QBUF 后直接等 PSC。
3. 保持 probe/其它外设路径不受影响；0018–0023 既有成果别改坏；改动放 `kernel/patches-build/extra/0024-*.patch`
   （或扩 0023，但补丁要能 `patch -p1 --dry-run --forward --fuzz=0` 过、venus `-Werror` 编过）。

## 约束
- 不碰设备、不跑全量构建；不碰 DTS/固件/构建脚本（除非必要，先说明）。
- 调试打印继续用 `dev_info`，关键字建议 `T2r5`/`T2r6`；关键路径（ISR/每条消息）限速，避免 log 风暴。

## Operator 侧配合（已确认流程）
- 上机：构建 → `fastboot boot` → 上传 `/tmp/venus-first-frame` → 运行 → 若挂死：用户手动进 fastboot →
  Operator `fastboot boot` 回 Linux（**不经 Android**）→ 读 `/var/lib/systemd/pstore/console-ramoops-0`
  （上次崩溃的全量 console，本次就是靠它拿到上面日志）。所以只要挂死前有 printk，我们都能抓到。
- 如果这轮想更保险，Operator 也可以在 `build-sky.sh` 临时开 `CONFIG_SOFTLOCKUP_DETECTOR`/`DETECT_HUNG_TASK`
  + `softlockup_panic=1`/`hung_task_panic=1`（让挂死变 panic 并打 backtrace；需要时告诉 Operator）。

## 验收
- Operator 上机 dmesg/pstore：
  - 定位到挂死点（有 handler 级/清理路径日志，或 backtrace）；
  - 且/或：收到 SOURCE_CHANGE（PSC）并出首帧（程序打印 `PASS NV12 320x256 differing bytes=0`）；
  - 无回归（其它外设、probe、/dev/video0/1 正常）。

## 回报（按 docs/workflow/CODEX-OPERATOR-HANDOFF.md §5 格式）
