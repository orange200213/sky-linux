# M14-T2-r5 验收报告（Operator）：❌ 首帧失败 + 内核硬挂死（无 panic 日志）

日期：2026-12-27 17:5x–18:1x。Codex 交付：`kernel/patches-build/extra/0023-media-venus-sm4450-gen2-avc-decode.patch`
（Gen2 H.264 解码：会话/属性/内部缓冲/输入输出/START/PSC/DRAIN/STOP/CLOSE；+904/-16，11 文件）、
`tools/m14-venus-first-frame.c` + 预编译 `out/tmp/m14-t2-r5/venus-first-frame`（722 KB，已上传设备 /tmp 运行）。

## 结论：❌ 未通过 —— V4L2 打开/协商/STREAMON/QBUF 都过了，但
## (1) 固件没给 SOURCE_CHANGE 事件（程序 poll 超时 FAIL）；(2) 随后内核硬挂死（无 panic/oops 输出，
## 无自动重启——panic=15 没触发，所以是挂死不是 panic）；SSH/网络全死，需手动重启。

- 补丁 dry-run（`--fuzz=0`）通过；`--initramfs-only --boot-image` 构建通过（~18:00，boot sha `6b6601ed…`）；
  上机无外设回归。测试程序正常执行到第一帧等待。

## 设备端输出（程序 stdout）
```
driver=qcom-venus card=Qualcomm Venus video decoder
OUTPUT H264
CAPTURE NV12
OUTPUT allocated 4 buffers, 491520 bytes each
STREAMON OUTPUT, 1191 bytes Annex B SPS/PPS/IDR
poll revents=0
FAIL waiting for SOURCE_CHANGE
→ 之后 SSH 立刻断开（设备挂死）；无 T2r5 STOP/CLOSE 日志
```

## 内核 console（pstore console-ramoops-0，上次崩溃启动的 57 KB 全量；**末尾没有任何 panic/oops 行**）
```
[   50.438249] qcom-venus aa00000.video-codec: T2r5 OPEN sid=40000001 AVC 320x256
[   50.438304] ... T2r5 tx sid=40000001 id=8  op=0x1000003 port=0 ret=0
[   50.438324] ... T2r5 tx sid=40000001 id=9  op=0x3000100 port=0 ret=0
[   50.438342] ... T2r5 tx sid=40000001 id=10 op=0x3000102 port=0 ret=0
[   50.438360] ... T2r5 tx sid=40000001 id=11 op=0x3000168 port=1 ret=0
[   50.438560] ... T2r5 tx sid=40000001 id=13 op=0x300010a port=0 ret=0
[   50.438583] ... T2r5 tx sid=40000001 id=14 op=0x300015b port=1 ret=0
[   50.438600] ... T2r5 tx sid=40000001 id=15 op=0x3000123 port=1 ret=0
[   50.439361] ... T2r5 tx sid=40000001 id=20 op=0x100000b port=1 ret=0
[   50.439384] ... T2r5 tx sid=40000001 id=21 op=0x3000103 port=1 ret=0
[   50.439397] ... T2r5 tx sid=40000001 id=22 op=0x3000105 port=1 ret=0
[   50.439410] ... T2r5 tx sid=40000001 id=23 op=0x3000120 port=1 ret=0
[   50.439423] ... T2r5 tx sid=40000001 id=24 op=0x3000124 port=1 ret=0
[   50.439436] ... T2r5 tx sid=40000001 id=25 op=0x3000128 port=1 ret=0
[   50.439449] ... T2r5 tx sid=40000001 id=26 op=0x3000107 port=1 ret=0
[   50.439462] ... T2r5 tx sid=40000001 id=27 op=0x3000108 port=1 ret=0
[   50.439474] ... T2r5 tx sid=40000001 id=28 op=0x3000155 port=1 ret=0
[   50.439487] ... T2r5 tx sid=40000001 id=29 op=0x100000b port=1 ret=0
[   50.439500] ... T2r5 tx sid=40000001 id=30 op=0x1000005 port=1 ret=0
[   50.439510] ... T2r5 START sid=40000001 port=1 scratch=5
[   50.439883] ... T2r5 QBUF sid=40000001 type=1 index=0 size=491520 used=1191
[   50.439918] ... T2r5 rx sid=40000001 op=0x1000003 port=0 flags=0x1
[   50.443367] ... T2r5 rx sid=40000001 op=0x100000b port=1 flags=0x1
[   50.443667] ... T2r5 rx sid=40000001 op=0x100000b port=1 flags=0x1
[   50.445536] ... T2r5 rx sid=40000001 op=0x1000005 port=1 flags=0x1
<-- 日志到此为止（之后没有任何 printk，包括 panic/Oops/BUG）
```
- 运行两次（`run` 与 `run2`+`dmesg -w` 流式抓取）结果一致：都是到 `rx op=0x1000005` 之后整机死掉。
- 第二次崩溃前我另起了 `dmesg -w` 经 SSH 实时往主机写，也只到这条。
- 第一次崩溃后曾手动进过 Android → pstore 被覆盖/失效；第二次按用户建议**崩溃后直接进 fastboot → `fastboot boot` 回 Linux（不经 Android）**，
  `console-ramoops-0` 成功保存下来了（57 KB，存在 `docs/m14-video/logs/20261227-1810-console-ramoops-crashed-boot.txt`）。
  **经验**：以后抓崩溃现场都用这个流程（崩溃 → 手动 fastboot → `fastboot boot` → 读 `/var/lib/systemd/pstore/console-ramoops-0`）。
- 没有 `HFI_SYS_ERROR_FATAL`，没有 `-110`，也没有 venus 相关 SMMU fault（TX/RX 的 flags 都是 0x1 成功）。

## 观察 / 给 T2-r5-r1 的线索
1. 程序侧：OUTPUT/CAPTURE 协商成功、4 个 491520 B OUTPUT buffer 分配成功、STREAMON OUTPUT 写了 1191 B
   Annex-B（SPS/PPS/IDR）、然后 `QBUF type=1 index=0 ... used=1191`（输入帧进队）→ **没有 SOURCE_CHANGE 事件**
   （firmware 没给 session property changed / source change 事件，也没见 input buffer done）。
2. `rx op=0x1000005`（收到后挂死）——它可能是 START/某个属性应答；此时对应的处理路径（或紧接着的
   清理路径 `T2r5 STOP/CLOSE` 还没打印）触发内核挂死。**挂死时没有任何 printk** → 疑似：
   - 在带 spinlock/IRQ disabled 的路径里死循环或死锁（如 Gen2 响应解析/队列 drain 越界循环、
     `v4l2_m2m` 回调里拿错锁）；或
   - 响应处理里解引用/写坏内存 → 但通常会有 oops（除非在 IRQ 上下文里连续崩到不能打印）。
   目前证据不足以断定，需下一轮加打印/检查。
3. 注意：程序在 poll 超时后打印 FAIL → 随后（很可能在 `close()`/STREAMOFF/清理）才挂死。也就是说
   挂死点可能在 **程序退出清理路径**（venus `vdec_close`/stop streaming/`venus_shutdown`）——
   但 `T2r5 STOP/CLOSE` 日志没出现，说明卡在更早处或打印没到达。
