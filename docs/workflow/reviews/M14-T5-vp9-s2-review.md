# M14-T5（VP9 阶段 2）验收报告：✅ 通过

日期：2026-12-28。编码：**Gemini**。Operator：审查、设备验收和归档。

交付包括 `0029-media-venus-sm4450-gen2-vp9-multiframe.patch`、`tools/m14-venus-vp9.c`、新增 `tools/m14-vp9-pack-superframe.py` 和忽略目录中的静态 ARM64 测试工具。0029 内核补丁本轮未改动。

## 结论

VP9 Profile 0 的 I+P、真实 Alt-Ref、`show_existing_frame`、多可见子帧 superframe、640×360 crop、3-pass 热复用/冷唤醒均已完成设备验收。Profile 2 10-bit 受控拒绝和后续 Profile 0 恢复通过；H.264 回归通过。**VP9 阶段 2 闭环通过**，没有新的内核补丁或重启需求。

## 补丁与构建检查

- 0029 对含 0018..0028 的缓存树执行 `patch -p1 --dry-run --forward --fuzz=0`：`hfi_gen2_dec.c`、`vdec.c` clean pass，无 fuzz。
- Venus 目录 `make -j4 ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- KCFLAGS=-Werror drivers/media/platform/qcom/venus/` 通过。
- `tools/m14-venus-vp9.c` 静态 AArch64 编译通过，ELF64 / EXEC / AArch64，无 INTERP 段。补充工具 SHA-256：`40b04781875c221beb9c9db9da090667cd6451f7a21460c33ec497e994f4c392`。
- 补充工具 host 与 AArch64 编译均通过 `-Wall -Wextra -Werror`；packer Python 语法检查通过；`git diff --check` 无问题。
- 0029 boot image SHA-256：`e33cbf5a2f6799b5806dcf6a416d6997d7caffdcb680d4c5cff0f6478abfa710`。设备运行 `Linux sky 7.3.0-sky #90`，通过 `fastboot boot` 临时启动，未刷写 boot 分区。补充验收部署了用户态工具和素材，无内核重编或设备重启。
- 补充归档：`backup/m14/20261228-vp9-s2-sef-supplement/`（增强版 C 工具、Python packer、静态 ARM64 二进制、验证日志和 SHA256SUMS；目录受 `.gitignore` 忽略）。

## 设备验收结果

原阶段完整输出见 [`20261228-1030-t5-vp9-s2-verify.txt`](../../m14-video/logs/20261228-1030-t5-vp9-s2-verify.txt)，SEF 和多 FBD 补充输出见 [`20261228-1125-t5-vp9-s2-sef-supplement.txt`](../../m14-video/logs/20261228-1125-t5-vp9-s2-sef-supplement.txt)。

1. **I+P**：320×256，24 帧×3 pass，72/72 帧哈希匹配，PTS 严格递增。
2. **真实 SEF / Alt-Ref**：设备 FFmpeg 7.1.6 两遍 `libvpx-vp9 -auto-alt-ref 6 -lag-in-frames 25` 输入。320×256 报告 `records=60 coded=85 shown=60 hidden=25 sef=24 superframes=11(max_sub=5)`；640×360 报告 `sef=25`。两者均 60/60 帧×3 pass，180/180 哈希匹配，PTS 单调。640×360 capture 为 640×384，COMPOSE 可见 crop 640×360。
3. **单 ETB → 多 FBD**：`m14-vp9-pack-superframe.py` 将 60 条输入 IVF 合为 44 条，其中 16 个 superframe 含两个可见子帧。工具报告 `coded=85 shown=60 hidden=25 sef=24(in_sf=16) superframes=27(max_sub=5,multi_shown=16)`。打包流先由设备 FFmpeg 软件解码与参考 NV12 位精确匹配，再由 Venus 单 pass 验收：`decoded=60/60 out_done=44/44 matched=60 mismatches=0 dup_ts=16`，`sha256_match=60/60`。这直接验证了一个 ETB 携带两个可见子帧以及多 FBD 的硬件路径。
4. **Profile 2 10-bit**：控件仅暴露 Profile 0，Profile 2 被受控拒绝；后续 Profile 0 恢复通过。原报告与日志记录 PSC 错误路径，无 SYS_ERROR 或 hang。
5. **H.264 回归**：multiframe 24 帧×3、FFmpeg 与 GStreamer 640×360/1280×720 全 PASS。
6. **解析门控和静音**：旧 `auto-alt-ref 1` 片段被 `--require-sef` 拒绝；单可见子帧流被 `--require-multi-shown` 拒绝。最终 `trace_probe=N`，最终 dmesg 错误关键词检查无输出。

## 实现与边界

补充工具逐个解析 superframe 子帧头，分别计数 `records/coded/shown/hidden/sef/in_sf`，并支持 `--inspect-only`、`--require-sef`、`--require-multi-shown`。packer 用于生成 Annex-B 合法的多可见子帧探测流。标准 WebM/Matroska packet 通常不含多可见子帧；这里的 Annex-B 合成测试专门验证固件和驱动在这种输入下的队列关联行为。

同流分辨率/crop 变化或固件 `min_count > dpb_count` 的真 DRC 仍按设计返回 `-ERANGE`，列为后续独立工作，不阻塞本阶段验收。

## 后续

阶段 2 已通过，不需要再下发补充任务包。下一步进入 VP9 阶段 3：720p/1080p、FFmpeg/mpv/rpi-ffmpeg 与 Firefox VP9 端到端验收。
