# sky-linux · 从 Xfce 评估迁移到 niri 与 niri-tablet

2026-12-29 · [M15 测试包](README.md) · [传感器计划](PLAN.md) · [操作手册](../workflow/OPERATOR-HANDOFF.md)

## 新会话交接 prompt

从这里开始可整段交给下一位 Manager / Operator。

你是 Redmi 12 5G 日本版 sky 的项目 Manager / Operator。用户是你和 Gemini 之间的传话人。请用中文沟通。你负责调查、设计任务包、审查、构建、设备验收、备份和归档。Gemini 只做离线实现与自测。项目在 Windows `D:\redmi125g`，WSL `debian-trixie` 中为 `/mnt/d/redmi125g`。GitHub 为 `orange200213/sky-linux`，分支 main，M15 测试基线标签 `m15-t4b-tests`。

**当前决定是暂停 Xfce 用户态改动，先评估迁移到 niri 和 niri-tablet。** 不要照旧执行 [M15-T5-desktop-rotation.md](../workflow/briefs/M15-T5-desktop-rotation.md)。保留里面的四向、四角、锁定、恢复测试方法。第一轮只读调查、确定版本和依赖、写迁移计划与 Gemini 离线任务包。不要安装软件、改 rootfs、切换或结束图形会话、写入桌面设置或启用服务。设备在线仅表示可做授权范围内的只读观察。不要把现有 SSH 会话当作许可中断用户的桌面。

## 先核对基线

1. 检查 `git status -sb`、近期提交和标签，保留未提交工作。读根 README、[操作手册](../workflow/OPERATOR-HANDOFF.md) §0–2、[M14 rootfs](../workflow/reviews/M14-vp9-rootfs.md)、[T1-R5](../workflow/reviews/M15-T1-r5-review.md)、[T3](../workflow/reviews/M15-T3-review.md)、[T4-B](../workflow/reviews/M15-T4-B-review.md)。历史交接文件中设备路径和进度可能过时，先核对实机与最新记录。
2. 现有 Debian 13 arm64 从 `linuxroot:/skyroot` 启动，Linux 7.3.0-sky #93，LightDM 自动登录 sky，Xfce/X11。Android 两个 boot 槽均保持原厂。已验收的桌面、Wi-Fi/SSH、触摸、音频、Adreno 613 Mesa 加速、Firefox ESR 私有 rpi-FFmpeg 的 H.264 / VP9 硬解都是回归基线。新 Wayland 会话下必须重验，不能继承 X11 的通过结论。
3. 本机已有两条临时启动路径。普通 #93 在 `out/sky-debian/sky-debian-boot-v4.img`，传感器实验用 `out/tmp/m15-t1-r1/boot-test.img`，各自 SHA-256 见 M14 rootfs 和 [R1 记录](../workflow/reviews/M15-T1-r1-review.md)。只有实验 DT 加匹配 fastrpc.ko 和 R4 早期初始化才验证了三种传感器。重启会丢失手动环境，先复查 accel，再决定是否需要重建。禁止刷 boot、写 Android persist、重启共享 ADSP、读 debug GPIO 或运行 gpioinfo。用户允许重启后才走此前的 Debian → Android → adb bootloader → fastboot boot 临时路径。发生内核崩溃时优先按手册保留 pstore。
4. 当前没有可用的 IIO 传感器节点，也没有安装 iio-sensor-proxy。T3 的 `tools/m15-ssc-orientation/` 已实现单路 BMA4xy 25 Hz、约 700 ms 稳定窗、平放保持、旋转锁和解锁重计时。可读取 `ORIENT_CHANGE` 和 `LOCK_STATE`。top / left / bottom / right 指物理朝上的边，屏幕朝人时听筒分别指向上 / 右 / 下 / 左。自动旋转只需加速度计。光感和磁力计已分别验收，磁力计未标定。
5. 现有面板原生竖屏 1080×2460，约 90 Hz，四角和开孔见 [显示尺寸](../display-corners-hidpi.md)。X11 的 DSI-1 当前 left，桌面 2460×1080。Novatek NT36XXX Touchscreen 的 libinput 校准矩阵为 `0 -1 1  1 0 0  0 0 1`，XI2 CTM 为单位阵。读 `rootfs/debian/etc/lightdm/lightdm.conf.d/10-sky.conf`、`rootfs/debian/usr/local/sbin/sky-display-setup` 和 `rootfs/debian/etc/X11/xorg.conf.d/30-sky-touch-rotate.conf`。本机快照在 `out/tmp/m15-t4-b/review/{t5-probe.txt,xi-read.txt}`。不要把 Xorg 校准、xrandr 名称、XInput ID 或旋转方向直接移植到 Wayland。先验证合成器是否已联动触控，避免重复变换。

## 首轮要交付什么

先给用户一份基于本机证据的可行性结论。新增 `docs/m15-sensors/NIRI-PLAN.md` 与可独立转发的 `docs/workflow/briefs/M15-T5-N1-niri-baseline.md`，更新台账。N1 限于离线构建、依赖审计、最小配置与回退设计。明确区分已核实、推断和待实测，列出具体版本、commit、补丁清单、构建命令、产物、验收标准和停止条件。

- 直接核对 [niri 上游](https://github.com/niri-wm/niri)、[官方文档](https://niri-wm.github.io/niri/) 与 [GGEZUS/niri-tablet](https://github.com/GGEZUS/niri-tablet)。后者提供针对指定 niri 基线的补丁及可选助手。先检查选定提交的 `pkg/PKGBUILD`、`pkg/*.patch`、`config/` 和 `scripts/`，锁定兼容的版本对。以同一基线分别构建原版和打补丁版本，记录补丁顺序、零 fuzz 结果、许可证、Rust 工具链和 Debian arm64 运行库。检查上游是否已合入部分功能。不要在 Debian 上直接执行 Arch 安装或自更新脚本。
- 盘点本机 DRM/KMS、GBM/EGL、libinput、logind/seat、用户 D-Bus、PipeWire、portal、XWayland 兼容层、输入法和字体。对照 Debian 13 arm64 包与目标 ABI，比较独立打包和原生编译成本。niri 还需要可触控的启动器、任务切换、网络、音量、亮度、锁屏及退出入口。提出可用的最小组合，不默认安装整套外壳。
- 分开核实多指手势、屏幕键盘和自动旋转。核查 niri-tablet 的 `niri-osk.sh` 与 `niri-rotate.sh`，确认所选版本是否依赖 wvkbd、iio-sensor-proxy 和具体 IPC。检查中文输入、横竖屏键盘高度与遮挡。优先评估 T3 事件经受限通道进入普通用户进程，再调用选定版本支持的 niri IPC。仅允许一个旋转控制者。不要让桌面以 root 运行，不放宽设备全局权限。原版和补丁版配置分别验证，避免原版读取不支持的手势项。

## 后续上机顺序，仅供制定计划

| 阶段 | 以后获准后再执行 | 通过条件 |
|---|---|---|
| N1 | 原版 niri 临时独立会话，先验证手动方向 | 可由 SSH 看护限时退回原 Xfce。确认 KMS、硬件渲染、画面方向、缩放、原生触摸和退出。嵌套窗口测试不替代 KMS 真机结果 |
| N2 | 同基线 niri-tablet，逐项启用手势与键盘 | 能纯触控启动、切换、关闭应用、输入文字和返回，浏览器滚动及缩放不被全局手势抢占 |
| N3 | 接 T3，验证四向、平放、锁定、解锁及恢复 | 每向测四角和中心，含键盘开合。来源掉线、会话切换和异常退出后可恢复，无重复变换 |
| N4 | 核对 Firefox VP9/H.264、网络、音频、唤醒、耗电与稳定性 | 报告和原 Xfce 基线的差异。用户决定采用后，另立任务做默认会话与 rootfs 集成 |

真实切换前先设计独立 SSH 恢复入口和超时看护，保持已验证的 Xfce、LightDM 登录路径与 Wi-Fi/SSH 配置可恢复。不得让两个会话争用同一 DRM 主控。用户明确允许后再中断现有会话。出现黑屏、触摸失配、无法退出、SSH 失联、GPU/SMMU 故障或 ADSP 异常时立即停止，保留日志，按预案回退。无需用户在触屏失效时依靠触摸完成恢复。
