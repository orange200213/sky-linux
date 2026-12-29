# M15-T5 · 四向自动旋转、触摸同步与会话恢复

> **已暂停，未执行。** 用户决定先评估 niri 与 niri-tablet。保留下文供查阅 X11 基线与验收方法，当前任务见 [HANDOFF](../../m15-sensors/HANDOFF.md)。不要直接实施本任务包。

Gemini 仅离线设计、实现、构建和测试，Operator 负责 SSH 上机及回退，用户配合转动和点按。仓库 `D:\redmi125g`，WSL `debian-trixie` 中为 `/mnt/d/redmi125g`。先读 `docs/workflow/OPERATOR-HANDOFF.md` §0、§2，`docs/m15-sensors/PLAN.md`、`T3-DESIGN.md` 和 `docs/workflow/reviews/M15-T3-review.md`、`M15-T4-B-review.md`。

## 要交付的结果

把已验收的 T3 物理方向事件接到**当前 Xfce/X11 会话**，做一套可临时运行、可锁定、可完整恢复的显示和触摸联动原型。将方向来源和桌面适配分开，给未来 niri/Wayland 保留接口。用户还在考虑桌面选型，本轮不确定发行版默认桌面，不切换桌面、不固化自启动。T4 的光感和磁力计不参与旋转。

## 本机现场与证据

- Debian arm64、Linux 7.3.0-sky #93。R1 临时 DT、FastRPC 模块和 R5 初始化由 Operator 负责。当前没有可用的 IIO 传感器节点，未装 iio-sensor-proxy。方向已经由 SSC BMA4xy 实测。读取 `tools/m15-ssc-orientation/`，优先原样复用 T3 的有界 `--live`、CSV 回放、`ORIENT_CHANGE`、`LOCK_STATE` 和锁文件。原有 25 Hz、700 ms 稳定窗、平放保持、解锁重计时已经过验收，禁止再开第二路 accel 或重复转换 Android 轴。
- 只读现场在 `out/tmp/m15-t4-b/review/{t5-probe.txt,xi-read.txt,xi-read.py}`。当前登录用户 sky，Xfce/Xorg，DISPLAY=:0，DSI-1 唯一连接，原生 1080×2460、约 90 Hz，当前 left，桌面 2460×1080，缩放 1、无反射。Xfce displays 配置为 Rotation=90。设备有 xrandr、xfconf-query、python3、libX11.so.6、libXi.so.6、libXrandr.so.2，没有 xinput 命令。不要依赖临时安装软件。
- 读 `rootfs/debian/etc/lightdm/lightdm.conf.d/10-sky.conf`、`rootfs/debian/usr/local/sbin/sky-display-setup` 和 `rootfs/debian/etc/X11/xorg.conf.d/30-sky-touch-rotate.conf`。LightDM 启动时已执行 left。Xorg 已为 Novatek NT36XXX Touchscreen 设置 libinput Calibration Matrix 为 `0 -1 1  1 0 0  0 0 1`。XI2 实测该值生效，Coordinate Transformation Matrix 和 libinput Calibration Matrix Default 都是单位矩阵。不要把 RandR 输出 CTM 色彩属性当作触摸 CTM。设备 ID 7、event2、输出名、会话路径均只作线索，运行时重新发现和校验。

## 实现范围

新增 `docs/m15-sensors/T5-DESIGN.md` 和独立 `tools/m15-ssc-rotation/`，含可运行入口、构建/校验脚本、测试、临时部署清单。输出统一放 `out/tmp/m15-t5/`。不得修改既有 T1–T4、内核、DTS、rootfs、LightDM、Xorg 配置、桌面配置文件、包列表或固件。不要操作真实设备、桌面或总线，不 SSH/ADB/fastboot，不 commit/push，不提交二进制、实测 CSV 或厂商材料。

### 1. 方向来源与用户会话

- 比较 IIO/iio-sensor-proxy、独立用户会话 D-Bus 接口与受限本地事件管道的可行性。给出选择依据并实现至少一条端到端可测路径。若用 D-Bus，仅用自有命名空间，检查名称冲突，不冒充或抢占系统服务。桌面后端只能在目标活动图形用户上下文中运行，禁止 root 直接控制 X、xhost 放开访问或复制认证凭据。若 T3 需要特权，明确只传固定格式事件和有限锁控制的权限边界。
- 无参仅帮助，默认只读探测或 dry-run。显式应用须有唯一输出、唯一内建直触屏、可验证的属性和活动 X11 会话。Wayland、歧义、多显示器复杂布局、非预期变换、设备消失、会话失效时安全停用。限制运行时长、重试次数和命令等待。区分锁屏、旋转锁和方向 unknown。过滤重复、过期和坏事件，来源退出/超时后不得沿用旧方向继续切换。提供脚本可控的锁定、解锁、状态和停止。

### 2. 显示与触摸的对应关系

T3 的名称表示**朝天的手机物理边**。屏幕朝使用者，听筒指向右时是 left，指向左时是 right。下表是基于本机启动配置的待验证目标。以原生面板归一化坐标 (u,v) 表示触摸，说明正反变换与矩阵相乘顺序，用非对称点和四角测试证明，实机点按后才能宣布映射正确。

| T3 | 听筒指向 | RandR 候选 | 目标桌面 | 目标归一化触摸 (x,y) |
|---|---|---|---|---|
| top | 上 | normal | 1080×2460 | (u,v) |
| left | 右 | left | 2460×1080 | (1−v,u) |
| bottom | 下 | inverted | 1080×2460 | (1−u,1−v) |
| right | 左 | right | 2460×1080 | (v,1−u) |

只选择一层做运行时补偿。若保留原 libinput 矩阵 L，核证 XI2 CTM 的组合次序，推导目标 T 下的补偿，例如确认总变换为 C·L 后用 C=T·L⁻¹。当前 left 下再次请求 left 应幂等且不重复旋转。保留模式、刷新率、缩放与其他输入设备。处理 xfsettingsd 异步回写，读回 RandR、实际根窗口尺寸及触摸属性验证，禁止循环争抢。考虑旋转时手指仍在屏上的情况。

### 3. 回退与触摸验收工具

- 首次写入前对显示和输入做完整快照，私有临时目录、会话和设备身份校验、单实例。先提供独立 SSH 可调用的恢复命令和限时看护，再允许显式应用。每步失败、部分成功、读回不符、超时、信号或异常退出都要有可验证回退。看护覆盖主进程被杀，恢复必须幂等。无法恢复时报告具体状态，不能静默成功。会话已销毁时禁止持旧 ID 写入新会话。
- 注销前停止当前控制、释放 T3，并说明如何验证 LightDM 与重新登录后的显示和触摸一致、重新发现后能恢复使用。检查 Xfce 会否持久化临时旋转，避免污染用户配置。不自动注销、重启显示管理器或修改自启动。实机注销由 Operator 与用户另行协调。
- 提供可以在手机上运行的四角点按测试页或轻量窗口，四角有内缩的编号目标和中心点，有明确退出方式。按真实窗口尺寸记录目标、触摸落点、误差、命中与漏点，识别镜像、错轴、重复触发和缩放问题。限制采集在本测试窗口，禁止全局记录用户输入。说明容差依据与失败判据。

## 离线自测与交付报告

使用模拟后端和本地只读 `out/tmp/m15-t3/review/{fourway.csv,locking.csv,fourway.log,locking.log}`，有缺项时明确列出。覆盖四向及 12 次切换、平放冷启与保持、锁定换边和解锁重计时、四角/中心/非对称点、连续多轮无累积误差、原始 left 幂等、乱序/重复事件、来源中断、非目标设备、多个输出、写一半失败、读回不符、恢复重入、进程退出和会话更替。用 mock 验证默认路径零写入，区分模拟与实测。若使用编译语言，提供 host、ARM64 构建与 ELF 依赖核对。脚本需核对设备现有解释器和依赖。报告测试、SHA-256、git diff --check、git status 和已知局限。

交付一套逐步可复制的 Operator 命令，按以下顺序组织。每步给出通过条件、失败时的撤销命令及预期日志。

1. 只读检查当前会话、输出、触摸矩阵及 T3 现场，演练 dry-run 和独立恢复入口。
2. 看护生效后进行一次限时手动四向切换，每向验证显示和四角、中心触摸，回到原始 left。任何一次不同步立即恢复并停止。
3. 接 T3 实时事件，用户配合四向、平放、锁定换边、解锁再确认。核查方向事件到显示及触摸生效的延迟，释放后无进程或订阅残留。
4. 验证异常退出恢复。经用户同意再验注销重登。出现 SSH 丢失、黑屏、触摸错位、SMMU fault、ADSP 异常、taint 或释放失败即停止。保留证据，不刷写、不自行重启。
