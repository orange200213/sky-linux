# M14-T5（VP9 阶段 2）验收报告：⚠️ 部分通过 —— I+P / Alt-Ref Superframe / 640×360 / Profile 2 拒绝均通过；`show_existing_frame` 尚未覆盖

日期：2026-12-28。编码：**Gemini**。Operator：构建 0029、上机验收和日志归档。

交付：`kernel/patches-build/extra/0029-media-venus-sm4450-gen2-vp9-multiframe.patch`（增量修改 `hfi_gen2_dec.c`、`vdec.c`）+ `tools/m14-venus-vp9.c` + 静态 ARM64 工具 `out/tmp/m14-t5/venus-vp9`。

## 结论

VP9 Profile 0 I+P、含 alt-ref superframe 的 320×256 / 640×360、3-pass 热复用与冷唤醒、Profile 2 受控拒绝及后续 Profile 0 恢复全部通过；H.264 回归通过。阶段 2 暂记 **部分通过**：本轮生成的 alt-ref superframe 素材未包含 `show_existing_frame`，所以尚未实测该语义，也没有证据确认单个输入包产生多个可见 FBD 的路径。

## 补丁与构建检查

- 0029 对含 0018..0028 的缓存树运行 `patch -p1 --dry-run --forward --fuzz=0`：`hfi_gen2_dec.c`、`vdec.c` 均 clean pass，无 fuzz。
- Venus 目录 `make -j4 ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- KCFLAGS=-Werror drivers/media/platform/qcom/venus/` 通过。
- `tools/m14-venus-vp9.c` 用 `aarch64-linux-gnu-gcc -O2 -static -Wall -Wextra -Werror` 重编通过；`readelf` 确认 ELF64 / EXEC / AArch64，无 INTERP 段。
- `build-sky-debian.sh --initramfs-only --boot-image` 增量构建成功。boot image SHA-256：`e33cbf5a2f6799b5806dcf6a416d6997d7caffdcb680d4c5cff0f6478abfa710`。
- 通过 `fastboot boot` 临时启动，未刷写 boot 分区。设备报告 `Linux sky 7.3.0-sky #90`，`trace_probe=N`，`/dev/video0` encoder、`/dev/video1` decoder，`MemTotal=3386968 kB`、`SwapTotal=3386364 kB`。
- 构建产物与源文件备份：`backup/m14/20261228-vp9-s2/`（含 boot、Image、DTB、0029、工具源码、SHA256SUMS）。

## 设备验收结果

完整命令输出与关键日志：`docs/m14-video/logs/20261228-1030-t5-vp9-s2-verify.txt`。

1. **I+P**：320×256、24 IVF records，3/3 sessions；每次 `decoded=24/24`、`out_done=24/24`、`eos_ev=1`、`mismatches=0`。总计 `sha256_match=72/72`，PTS 严格递增，PASS。
2. **320×256 Alt-Ref / Superframe**：60 frames、3/3 sessions；`superframes=6`、每次 `decoded=60/60`、`mismatches=0`。总计 `sha256_match=180/180`，PTS 单调，PASS。
3. **640×360 Alt-Ref / Superframe**：`SOURCE_CHANGE NV12 640x384`、stride 640、scanlines 384、可见 crop 640×360；60 frames、3/3 sessions，`mismatches=0`，`sha256_match=180/180`、PTS 单调，PASS。
4. **Profile 2 10-bit**：`vp9_profile max=0` 且 menu index 2 返回 `EINVAL`；`--expect-reject` 收到 `PSC_POLLERR errno=5` 并 PASS。dmesg 显示 `prof=1 bd=0xa000a`、回复 `-95` 和 session error；没有 `SYS_ERROR` 或 hang。紧接着 Profile 0 24 帧恢复测试 PASS（24/24，24/24 hashes）。
5. **H.264 回归**：`venus-multiframe` 24 帧×3，0 mismatches；`m14-play-h264.sh test` 的 640×360 与 1280×720 FFmpeg/GStreamer 检查全部 PASS。
6. **接口与静音**：`v4l2-ctl` 列出 `H264 VP90`，profile menu 仅 0；Firefox `v4l2test` 显示 `V4L2_OUTPUT_FMTS: H264 VP90`、`V4L2_SUPPORTED TRUE`。trace off 时普通通过路径无 T2r；Profile 2 的预期错误路径留下上述受控错误日志。

## 素材修正与未决项

最初按单遍命令生成的两个 alt-ref 片段都被工具识别成 `mode=ip`，不能作为 Alt-Ref 验收证据。设备 FFmpeg 7.1.6 的 `libvpx-vp9` encoder help 明确写着 `-auto-alt-ref` 仅支持 2-pass。Operator 改用两遍编码后，工具报告 320×256 与 640×360 均 `mode=altref superframes=6`，并在修正后的素材上重跑全部 3-pass；详见验证日志。已把两遍编码命令补入 `M14-T5-vp9-s2.md` 和 `VP9-DESIGN.md` §4.1。

另对两种分辨率两遍编码 IVF 的每个 superframe 内部 VP9 子帧头做只读解析：各 60 records、6 superframes、66 coded components，其中 6 hidden / 60 shown、`show_existing_frame=0`。现有 `inspect_vp9_record()` 在发现 superframe 后立即返回，未检查其中各子帧头，因此其 `sef` 统计不能证明 superframe 中不存在 show-existing。阶段 2 原计划还要求 show-existing 场景及多 FBD / `PROP_PICTURE` 绑定；当前实测只证明 superframe/隐藏 Alt-Ref 解码位精确，**需要 Gemini 补充可复现的 show-existing 输入并增强工具对 superframe 子帧的识别，或基于可靠协议证据修订验收方案后再关闭此项**。

同流分辨率/crop 变化或 `min_count > dpb_count` 仍按本轮约定返回 `-ERANGE`，VP9 DRC 留待独立任务。

## 后续

1. 通过 bridge 把本报告的 `show_existing_frame` / multi-FBD 未决项交给 Gemini，要求提供实际可复现的输入与验证方法；Operator 收到新交付后补充验收。
2. 该项闭环后进入 VP9 阶段 3：720p/1080p、FFmpeg/mpv/rpi-ffmpeg 与 Firefox VP9 端到端。
