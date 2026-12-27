# Operator（我） + Codex（写驱动/代码）协作交接文档
> **说明（2026-12-27 更新）**：编码 agent 可以是 **Codex** 或 **Gemini**（M14-T2-r5-r1 起交接 Gemini）；本文档对两者通用。
> 目录索引 / M14 轮次台账见 \docs/workflow/README.md\；每轮 Operator 验收清单见 \docs/workflow/CHECKLIST.md\。
> 交给新 agent 的入口 = 对应的**自包含**任务包 \docs/workflow/briefs/<轮次>.md\（不依赖之前对话）。
> 若 agent 访问不到本机 WSL 的缓存树，让它在仓库内改文件即可，编译/dry-run 自测由 Operator 代跑。


适用范围：`D:\redmi125g`（sky-linux，Redmi 12 5G / SM4450）后续内核驱动与用户态代码工作（当前 M14 视频解码）。

## 1. 角色分工

| | **Operator（我，会话里的 agent）** | **Codex（app / CLI）** |
|---|---|---|
| 设备 | 唯一有权操作手机：`fastboot boot`、SSH、串口已禁、`adb`、抓 dmesg/journal/pstore | **不碰设备**（不运行 adb/fastboot/ssh，不刷写任何分区） |
| 构建 | 跑 `tools/build-sky-debian.sh`（全量 / `--initramfs-only --boot-image`）、部署 rootfs、重启进新内核 | 只在代码层做**轻量验证**：`patch --dry-run`、手改后 `make` 单个目标（见 §3）或交给 Operator 全量构建 |
| 代码 | git 提交/推送、改文档、写任务包、把关最终 diff | 写内核补丁（`kernel/patches-build/extra/NNNN-*.patch`）、DTS、构建脚本、rootfs 脚本、用户态代码 |
| 测试 | 上机验证、采集日志、回传失败现场给 Codex | 根据回报修下一版 |
| 红线 | 内核缓存树 `/root/sky-build/linux-7.3-2d2255712702` **绝不能删**（只增量编译） | 同左；`kernel/patches-build/*.patch`（顶层）**不要改**（会改 patch_id 触发全量重建）；新补丁只放 `extra/`，编号递增、勿复用已删编号 |
| 文档 | 每次上机结论写 `docs/...`、提交 | 在补丁头写清 Subject/出处（可参考 cheip-os / postmarketOS 上游补丁） |

> 关键：Codex 的产出**必须能让 Operator 一条命令构建**；Operator 的回报**必须能直接粘回 Codex**（含 dmesg 原文/关键行）。

## 2. 给 Codex 的硬环境事实（每条任务包都自带，别假设它记得）

- 仓库：`D:\redmi125g`（WSL 里 `/mnt/d/redmi125g`）；WSL 发行版 `debian-trixie`。
- 内核缓存树：`/root/sky-build/linux-7.3-2d2255712702`（7.3，**只能增量**；不要 `make clean`/删目录）。
- 补丁约定：
  - 只在 `kernel/patches-build/extra/` 加新补丁（下一个可用编号 `0017`，**不要复用已删的 0016/0017 旧内容编号之外的东西** —— 现在 0016 已被 `0016-bt-qca-skip-ibs-suspend-for-wcn3950.patch` 占用，新编号从 **0017** 开始）；
  - `tools/build-sky.sh` 会幂等 apply：先 `patch --dry-run`，已打过的跳过；补丁要能对**已打补丁的缓存树**用 `patch -p1 --dry-run --forward` 验过（在 WSL 里跑）。
  - 不要改 `kernel/patches-build/*.patch`（顶层已有 000x），也不要改 `kernel/configs/sky-m1.config` 之外的随机基线（config 项在 `tools/build-sky.sh` 的 `--enable/--disable` 列表里加，并加进 verify 列表）。
- DTS：直接改 `D:\redmi125g\dts\sm4450-xiaomi-sky.dts`（build 会拷进内核树），保持 Tab 缩进、LF 换行。
  - 上游 dtsi（`sm4450.dtsi`、`gcc-sm4450` 等）如果要改：写 `extra/` 补丁去改 `/root/sky-build/linux-7.3-2d2255712702/arch/arm64/boot/dts/qcom/sm4450.dtsi`（或在我们的 dts 里用节点覆盖）。
- 构建命令（**由 Operator 执行**，Codex 不要跑全量）：
  - 只内核 + boot 镜像（最常用，~1–2 分钟）：
    `wsl.exe -d debian-trixie -- bash -c 'bash /mnt/d/redmi125g/tools/build-sky-debian.sh --authorized-key /mnt/c/Users/orange/.ssh/id_ed25519.pub --initramfs-only --boot-image'`
  - 全量（内核+rootfs+boot，~3–4 分钟；改了 `rootfs/debian/**` 脚本/文件但没有改包列表时用）：
    `wsl.exe -d debian-trixie -- bash -c 'bash /mnt/d/redmi125g/tools/build-sky-debian.sh --authorized-key /mnt/c/Users/orange/.ssh/id_ed25519.pub --boot-image'`
  - 改 rootfs **包列表**（`build-sky-debian.sh` 里 `PACKAGES`）→ mmdebstrap 全重来 ~14 分钟，**攒着一起改**。
- 设备：平时在 Linux（WiFi SSH `root@192.168.1.186`，从 WSL 用 key `/root/.ssh/id_ed25519` + `UserKnownHostsFile=/root/.ssh/known_hosts_sky`）；回 Linux 常用 `fastboot boot D:\redmi125g\out\sky-debian\sky-debian-boot-v4.img`（USB 需插 PC，且 `usbipd` 4-1 没 attach 给 WSL 时 Windows 才能用 adb/fastboot）。
- 禁止：读 `/sys/kernel/debug/gpio`/`gpioinfo`（会 hang 死机）；刷写 `boot_a/boot_b`；随意 `reboot` 打断 Operator 测试。
- 已禁用/不要重新打开的坑：ttyGS0/ACM 串口控制台（已从 gadget/console 移除，别再要 getty）；APSS 硬件看门狗（hypervisor 占用，别加 `qcom,kpss-wdt`）；qcacld/icnss（M8 已换主线 ath10k_snoc，别碰 `out/sky/wifi`）。
- 文本/引用坑：PowerShell 调 `wsl.exe bash -c '...'` 内联时 `$var`、引号、`|` 会被 PowerShell 吞 → 脚本一律写文件再 `wsl bash /mnt/d/redmi125g/out/tmp/xxx.sh`；git 会把 checkout 过的脚本写 CRLF → build 脚本里已 `tr -d '\r'`，其它脚本改完可 `sed -i 's/\r$//'`。
- 日志/文档：`docs/m13-handoff/`、`docs/m14-video/PLAN.md`（M14 现状与计划先看它）、`docs/m8-m9-handoff/`。

## 3. Codex 可以自己做的轻量验证（不用设备、不用全量构建）

```bash
# 1) 补丁能否干净 apply（对当前已打补丁的缓存树）
cd /root/sky-build/linux-7.3-2d2255712702
patch -p1 --dry-run --forward < /mnt/d/redmi125g/kernel/patches-build/extra/00NN-xxx.patch

# 2) 应用后语法/编译抽查（只编受影响的文件/子树；不要 clean）
#    - C 文件：make -C /root/sky-build/linux-7.3-2d2255712702 ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- M=drivers/media/platform/qcom/venus modules   （如驱动是 built-in 则直接编目标 .o：make ... drivers/media/platform/qcom/venus/iris_probe.o 等）
#    - 设备树：make -C /root/sky-build/linux-7.3-2d2255712702 ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- qcom/sm4450-xiaomi-sky.dtb
# 3) DTS 检查：fdtget <dtb> <path> <prop> | grep ...
bash -n tools/build-sky.sh tools/build-sky-debian.sh   # 改脚本时
```
> 注意：直接 `patch` 改了缓存树后，**补丁文件与树要一致**（Operator 构建时若发现已应用会跳过；要回退就在树里 `patch -R`）。
> 编译验证完毕后，把改过的树文件与 `extra/` 补丁同步回仓库（dts/ 或补丁），别只留在缓存树里。

## 4. 任务包（Brief）模板 —— Operator 写给 Codex

每个 Brief 一个 markdown 文件（`docs/workflow/briefs/M14-T1-xxx.md`），内容固定 6 段：

```markdown
# [任务名]（编号）
## 目标（一句话）
## 背景 / 现状（只放必要事实 + 指向 docs/... 的路径）
## 要改的文件 / 预期做法（补丁编号、DTS 节点位置、参考上游 compat/驱动文件路径）
## 约束（红线：不改什么、不碰设备、增量编译、dry-run 必须过）
## 验收标准（Codex 自测：dry-run patch 过 + 相关 .o/dtb 编译过；Operator 上机：dmesg 出现 XXX、/dev/video0 出现…）
## 回报格式（见 §5）
```

写 Brief 的规则：
- 一个 Brief = 一个可独立回滚的逻辑改动（例如「T1 内核媒体配置 + gcc GDSC 节点」和「T2 venus 驱动 sm4450_res + DTS vidc 节点」分开）。
- 把 Codex 需要的行号/符号名/参考文件路径写全（它看不到我们的会话历史）；不确定的事实标 `TODO 需 Codex 查`，别让它猜。
- 明确「**不要**顺手改其它东西」。

## 5. Codex 回报格式（粘贴回 Operator）

```
结果：成功 / 部分 / 失败
改动文件：
  - M dts/sm4450-xiaomi-sky.dts（说明）
  - A kernel/patches-build/extra/0017-xxx.patch（说明）
自测：
  - patch --dry-run: OK/失败（贴关键行）
  - 编译目标: OK/失败（贴最后 20 行）
需要 Operator 上机验证的点：
  - dmesg 关键字 / 期望
风险 / 未决：
  - ...
```

## 6. 工作循环（效率最高的节奏）

1. **Operator 写 Brief**（30 秒–1 分钟）→ 交给 Codex（见 §7）。
2. **Codex 写代码 + 自测**（dry-run + 单目标编译）→ 按 §5 回报。
3. **Operator 审查 diff**（`git status/diff` + 补丁头/命名/红线）→ 跑构建（**优先 `--initramfs-only --boot-image` 1–2 分钟**，只有改了 rootfs 文件才用全量）。
4. **Operator 上机**：fastboot boot → SSH → 抓 `dmesg`/`journalctl`/`/dev/video*`/功能验证 → 写 `docs/.../logs/...txt`。
5. **Operator 把失败现场（原始关键行，不截太多）粘回 Codex** → 下一轮。
6. 功能达标后：Operator 写文档 + commit/push（**Codex 不 push**；用户要求 M8/M9 那种“不完整不推”的规则默认遵守：功能没验收前只本地 commit，验收后才 push）。

提效要点：
- **别让 Codex 干等构建**：Codex 自己只跑单目标编译/dry-run；全量构建、重启、上机全由 Operator 串行做。
- **一次只改一层**：配置 → GDSC/时钟 → 驱动 res → DTS → 用户态；每层都上机看一眼 dmesg（失败早发现，别攒大补丁）。
- **DTS 改动最便宜**（只重建 dtb+Image → `--initramfs-only --boot-image` 1–2 分钟）；**rootfs 包改动最贵**（14 分钟）→ 用户态工具（v4l-utils/ffmpeg/gstreamer）一次性列好一起加。
- **失败现场要给原文**：dmesg 关键 20–40 行 + 当前 DT 节点 + 补丁名；比“没反应/不行”快十倍。
- **会话上下文隔离**：Codex 新开会话不记得设备历史 → 每个 Brief 顶部贴 §2 的红线摘要（可以写成一行引用 `docs/workflow/CODEX-OPERATOR-HANDOFF.md §2` + 关键 5 条）。
- 反例（避免）：给模糊目标“把视频解码搞通”；让 Codex 自己刷机/重启；一次 Brief 改 5 个补丁 + DTS + rootfs 包列表。

## 7. 怎么把 Brief 交给 Codex

- 已确认本机：**Codex 桌面 app** 已安装（`C:\Users\orange\.codex`，且 `D:\redmi125g` 已登记为 project），但 PATH 里**没有** `codex` CLI（`where codex` 为空）。
  - 最省事：把 Brief 文件内容（或让其读 `D:\redmi125g\docs\workflow\briefs\M14-T1-*.md`）贴到 Codex app 里 **D:\redmi125g** 项目的会话。
  - 若装 CLI：`npm i -g @openai/codex` 后可用
    `codex exec --full-auto --cd D:\redmi125g "阅读 docs/workflow/briefs/M14-T1-kernel-media-venus-gdsc.md 并照做；完成后按 §5 格式回报"`（PowerShell；WSL 里需 node 可用再跑，或直接在 Windows 上跑）。
    Operator（我）就可以在 PowerShell 里直接调 CLI 跑 Brief、读回报、接着构建上机。
  - 若用 IDE 的 ACP（JetBrains 里有 `codex-acp`）：同一 Brief 直接贴。
- Operator 侧（我）负责：写/改 Brief、审查 Codex diff、跑构建/上机/日志、写 docs、commit/push、更新下一轮的 Brief（把失败现场写进去）。

## 8. M14（视频解码）已拆好的任务包（按序交 Codex）

- **T1** `docs/workflow/briefs/M14-T1-kernel-media-venus-config-gdsc.md`
  —— 内核 Kconfig（`tools/build-sky.sh` 加 `MEDIA_SUPPORT`/`VIDEO_DEV`/`V4L_MEM2MEM_DRIVERS`/`VIDEO_QCOM_VENUS`
  等 + verify）＋ `gcc-sm4450` GDSC 子节点（`sm4450.dtsi` 补丁，`gcc_vcodec0_gdsc`/`gcc_venus_gdsc`）。
  验收：构建过；上机 dmesg 无新增错误（venus 节点还没加应不会 probe）。
- **T2** `docs/workflow/briefs/M14-T2-venus-sm4450-res-dts-vidc.md`
  —— venus 驱动加 `qcom,sm4450-venus`（参考 `qcm2290_res`，`VPU_VERSION_AR50_LITE`、`HFI_VERSION_4XX`、
  `fwname = "qcom/venus-7.0/venus.mbn"`，频率用原厂 `allowed-clock-rates` 133.3/240/365/384 MHz 等）；
  DTS 加 `video-codec@aa00000`（reg 0xaa00000 0xf0000、irq GIC_SPI 174、`memory-region = <&video_mem>`、
  clocks/clock-names、`power-domains = <&gcc GCC_VENUS_GDSC>, <&gcc GCC_VCODEC0_GDSC>` + names "venus"/"vcodec0"、
  `iommus = <&apps_smmu 0x1980 0x20>`、interconnect、`firmware-name`）；`build-sky-debian.sh` 固件校验加
  `qcom/venus-7.0/venus.mbn`。验收：上机 `dmesg | grep -iE 'venus|qcom-venus'` 看到 probe 成功、
  `ls /dev/video*` 出现、固件加载无 `-ENOENT`/`-EINVAL`。
- **T3** 用户态：rootfs 包列表 + 验证脚本（`v4l-utils`、`ffmpeg`/`gstreamer1.0-*`），Operator 一次重打 rootfs（14 min）。
- **T4** 硬解实测与调参（H.264 / HEVC，CPU 占用、功耗、dmesg、`v4l2-compliance`）。

> 现状调研细节全部在 `docs/m14-video/PLAN.md`（原厂 DT vidc 节点、GDSC 行号、固件 sha256、缺口清单）。
