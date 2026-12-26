# M11+ 工作方式：Operator（本机 agent）+ Coder（Codex）分工设计

目标：把「**验证/脚本/工具/调试/测试循环**」和「**写代码**」清楚拆开，让 Codex 只产出
可审查的补丁，本机 agent（operator）负责一切与真实设备、构建、抓日志相关的事，
每一轮都能复现、能回滚、有验收标准。

---

## 1. 角色与职责

| | **Operator（本机 agent / 本会话）** | **Coder（Codex）** |
|---|---|---|
| 设备 | 独占：`fastboot boot`、WSL、usbipd、SSH、串口、抓 dmesg/sysfs | 不接触设备 |
| 构建 | `tools/build-sky*.sh`（增量）、部署 rootfs、校验符号/vermagic/dtb | 不跑构建（可读我们贴的编译错误自行修） |
| 脚本/工具 | `tools/audio-check.sh` 等探测脚本、boot/deploy 流程、日志归档到 `docs/audio-handoff/logs/` | 不需要 |
| 代码 | 集合/应用 Codex 补丁，必要时写小配置；维护仓库（DTS 文件、build 脚本、rootfs overlay）、git 提交/推送 | **只写代码**：内核补丁、DTS 改动、新驱动（C）、配置文件 |
| 文档 | `HANDOFF.md` / `WORKFLOW.md` / `NEXT-PROMPT-codex.md`、README、roadmap | 在补丁里写 `Subject`/`Signed-off-by`/必要注释 |
| 验收 | 真实设备日志 + 用户态行为（aplay/amixer/nmcli/bluetoothctl/截图） | 输出「补丁 + 依据 + 自查清单」，由 operator 验证 |

**信息流**：所有给 Codex 的事实都写进任务书（Codex 看不到本机设备/缓存树）。
任务书里要包含：目标行为、涉及文件的**源码摘录**或仓库路径、精确约束（补丁格式/路径/不许做什么）、
验收标准、回传格式。

## 2. 产物与路径约定

```
docs/audio-handoff/
  HANDOFF.md              # 全部硬件/DT/驱动/配置事实 + 分阶段计划（本目录主文档）
  WORKFLOW.md             # 本文件
  NEXT-PROMPT-codex.md    # 当前这一轮可直接粘贴给 Codex 的任务书（每轮更新）
  tasks/M11-NN-*.md       # 历史任务书归档（可选，按轮次保存）
  logs/YYYYMMDD-HHMM-*.txt# operator 采集的设备/构建日志（每轮一份）
  vendor-audio-nodes.dts  # 原厂 DT 音频节点摘录（证据）
```

* **内核代码补丁** → `kernel/patches-build/extra/NNNN-<slug>.patch`
  （`tools/build-sky.sh` 每次构建用 `patch --dry-run` 幂等应用；**不进 `patch_id`**，
  所以不会触发全量重建；编号从 0005 起，避免和已有 0003/0004 冲突）。
* **DTS** → 直接编辑仓库文件 `dts/sm4450-xiaomi-sky.dts`（**2026-12-26 已从 patch 模式迁移为
  完整文件**；`build-sky.sh` 检测到该文件存在且含 `#include` 就直接用它，不再打
  `dts/sky-wifi-snapshot-4g.patch`。dtb 已确认与迁移前逐字节一致：
  `dd115824f9815618cebeb05483ff58f7170be7ccfbe9469dacb44bd2ed2eaf37`）。
  回退可用 git。
* **内核配置** → `tools/build-sky.sh` 的 `--enable` 与校验列表（operator 改；Codex 只需在
  任务书里列期望符号）。
* **rootfs 用户态包/服务** → `tools/build-sky-debian.sh`、`rootfs/debian/...`（operator 改；
  包列表变化会重新跑 13 min mmdebstrap bootstrap，**批量加包**）。

## 3. 一轮循环（PDCA）

1. **准备（operator）**：把当前症状/目标写成任务书 → `docs/audio-handoff/NEXT-PROMPT-codex.md`
   （含：背景一句、要改的文件与摘录、约束、验收标准、输出格式）。
2. **编码（Codex）**：只回一个或多个 unified diff + 简短说明 + 自查清单。不附整文件大段代码，
   不修改无关逻辑。
3. **集成（operator）**：
   * 保存补丁（`kernel/patches-build/extra/NNNN-*.patch` 或 `git apply` 到 dts/仓库文件）；
   * `bash tools/build-sky-debian.sh --initramfs-only --boot-image`（内核+DTS+boot 镜像，
     增量 1–3 分钟）；需要 rootfs 时去掉 `--initramfs-only` 并加 `--authorized-key ...`；
   * 检查编译错误/警告；失败就贴回给 Codex（把任务书切到 debug 模式）。
4. **上机（operator）**：
   * 设备在 Android：`adb reboot bootloader; fastboot boot out/sky-debian/sky-debian-boot-v4.img`
   * USB attach：`usbipd attach --wsl debian-trixie --busid 4-1` → `out/tmp/wsl-dhcp.sh`
     → `out/tmp/ssh-dev.sh <script>`（或 `ssh root@192.168.7.1`，host key 变更先
     `ssh-keygen -f /root/.ssh/known_hosts_sky -R 192.168.7.1`）；
   * 跑 `tools/audio-check.sh` / 具体播放录音命令；日志存 `docs/audio-handoff/logs/`。
5. **判定**：通过 → 更新 HANDOFF/README/roadmap，git commit+push；不通过 → 用日志写下一轮
   任务书回到 2。
6. **回 Android**：`sky-reboot-android`（root SSH 或桌面菜单），再 `fastboot boot` 回来。

一次只推进 1 个阶段（见 HANDOFF §5）；每轮改动尽量 ≤ 1 个补丁 + 1 处 DT。

## 4. 给 Codex 任务书的固定模板

```markdown
# 任务 M11-NN：<一句话目标>
## 背景（只给必要事实）
（芯片/驱动/当前 dmesg 关键行；引用 HANDOFF.md 章节号）
## 要改的文件（精确路径）
- 内核：sound/soc/qcom/sc8280xp.c（7.3.0-sky 缓存树；给出需要插入位置的上下文 10–20 行）
- DTS：dts/sm4450-xiaomi-sky.dts（给出当前相关节点全文）
## 要求 / 约束
- 输出 unified diff（`--- a/<path>` `+++ b/<path>`），一个补丁只做一件事；
- 不改无关代码；不引入新 config 依赖（如需，列出来让 operator 加）；
- 不许假设能看到设备/缓存树（需要摘录就明说）；
- 遵守 runtime 约束（无模块加载、DTS 在仓库文件直接改）。
## 验收标准（operator 会在设备上查）
- 例如：dmesg 出现 `qcom-q6apm ...`；`/proc/asound/cards` 有 card；`aplay -l` 列出 hw:0,0...
## 回传格式
- 补丁文件名建议 + 变更点列表 + 自查（编译/边界/风险）+ 若有不确定性列出来
```

## 5. 护栏（Codex 也要知道）

* 设备：**不刷 `boot_a/boot_b`**，只 `fastboot boot`；Linux 回 Android 用 `sky-reboot-android`；
  不要读 `/sys/kernel/debug/gpio` 或 `gpioinfo`（TLMM XPU 保护会导致 hang）。
* 内核：**不删缓存树** `/root/sky-build/linux-7.3-2d2255712702`；只增量编；内核代码走
  `kernel/patches-build/extra/`（不进 `patch_id`）；不要改 `kernel/patches-build/*.patch`
  （会改 `patch_id` 触发 30+ 分钟全量重建）。
* rootfs：包列表改动 = 13 分钟重来；能放进一次就一次。
* WSL：`wsl --terminate` 后要重新注册 binfmt（`echo -1 > .../qemu-aarch64; cat
  /usr/lib/binfmt.d/qemu-aarch64.conf > .../register`）；每次新 rootfs 部署后清 SSH known_hosts。
* 未提交的改动别丢：`git status` 先看；每轮通过后 operator commit + push。

## 6. 当前一轮（M11）的分工切分（建议）

| 轮次 | Operator | Codex |
|---|---|---|
| M11-01 | 改 `tools/build-sky.sh` 配置 + `tools/build-sky-debian.sh` 包；增量构建 rootfs+boot；启动设备抓 Phase 0 日志（`logs/`） | —（等日志） |
| M11-02 | 把 Phase 0 日志 + DTS/驱动摘录写进任务书；应用 Codex 补丁；构建/启动/收集日志 | 写 `sm4450-sndcard` 兼容项 + `sound` 节点 + 三处宏时钟修正 |
| M11-03 | 跑 aplay/arecord/amixer 测试（耳机/麦克风），日志回传 | 根据日志修 wcd937x/q6apm/bindings 问题（如有） |
| M11-04 | 拉 `aw87xxx_acf.bin` 等原厂文件（需设备回 Android）；写 I2C 节点与驱动测试步骤 | 写最小 AW87xxx I2C 驱动（Phase 3）或 UCM/PipeWire 配置建议 |
| M11-05 | 装 PipeWire/WirePlumber/UCM、桌面音量、BT A2DP 测试、更新文档 | （按需） |

## 7. 什么时候让 Codex 直接改仓库 vs 只给补丁

* 内核源码（`sound/`、`drivers/`）：缓存树里的文件不在 git 仓库里 → **补丁文件**
  （`patches-build/extra/`）是唯一入仓库形式；Codex 给 diff，operator 保存并构建。
* DTS（`dts/sm4450-xiaomi-sky.dts`）、rootfs overlay（`rootfs/debian/...`）、build 脚本：
  仓库内的普通文本文件 → Codex 可直接给 diff（`git apply` 即可），由 operator 审阅/构建/提交。
* rootfs 包列表 / Kconfig（`tools/build-sky.sh`）：operator 改（一行式），不需要 Codex。
