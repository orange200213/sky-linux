# M15-T3 · BMA4xy 四向判断与旋转锁定

Gemini 离线任务。先读 docs/workflow/OPERATOR-HANDOFF.md §0、§2，docs/m15-sensors/PLAN.md、T2-DESIGN.md 和 docs/workflow/reviews/M15-T2-review.md。仓库 D:\redmi125g，WSL debian-trixie，设备 Debian arm64 #93。T2 六面已通过。目标是输出稳定的方向事件，为之后的桌面和触控适配提供输入。

## 输入与边界

真实数据位于 out/tmp/m15-t2/review/，备份 backup/m15/t2-sixface/，包括 face_{up,down,left,right,top,bottom}.csv、static30s.csv、六面分析与采样日志。不得将本地 CSV 提交入库。原始 SSC 轴向为左边向上 −X、右边向上 +X、听筒朝上 +Y、充电口朝上 −Y、屏幕向上 +Z、屏幕向下 −Z。不要重复应用 Android orient。Z 正反存在静态不对称，勿直接写死校准值。

## 交付

1. 新增 docs/m15-sensors/T3-DESIGN.md 和 tools/m15-ssc-orientation/ 的源码、Makefile、模拟单测。保持已验收的 T1、R4、R5、T2 工具不变。复用 T2 的动态发现、属性门禁、25 Hz 有界采样及 DISABLE/关闭逻辑。默认离线模式，显式开启实机，支持有上限的运行时长与中断退出。无需同时开启第二路采样。
2. 实时和 CSV 回放共用同一状态机。用明确的物理上边名 top、bottom、left、right，不提前绑定桌面旋转角度。初始不确定可用 unknown。考虑平放、近对角线、抖动、动态加速度、异常或不可靠样本、时间戳倒退和长间隙。使用基于时间的稳定窗口与滞回，稳定约 0.5–1 秒后只发一次变更；平放、数据中断与边界抖动保持原方向，清除陈旧候选。说明阈值和可测依据。
3. 提供可脚本控制的锁定/解锁，锁定不输出新方向，解锁后重新累计稳定时间。输出带时间戳的变更事件、状态与退出摘要，区分拒绝原因、实际切换延迟。提供在线锁定演示与可重复的离线操作方式。进程重启能从新样本重新确认方向。
4. 用真实六面独立回放，验证正反平放不触发旋转、四边符合上表、30 秒静置不误切。用明确标注的模拟或拼接数据覆盖每个方向三次、对角抖动、平放换边、锁定期间换边、解锁、间隙、损坏输入和退出，勿将拼接数据当成实机连续旋转。给出 host 及静态 AArch64 编译、自测、readelf、SHA-256、git diff --check 与实机命令，产物 out/tmp/m15-t3/。

## Operator 上机

先确认 R5 初始化环境，短测释放及系统健康，再由用户配合四边切换各三次、平放、锁定与解锁，验证无误切和延迟。发现新增 SMMU fault、远端异常、taint 或退出异常即停止。T3 不修改屏幕、触控、Xfce、niri、D-Bus 或 systemd 配置。Gemini 不操作设备、不改内核缓存、DTS、rootfs、打包脚本，不 commit/push。
