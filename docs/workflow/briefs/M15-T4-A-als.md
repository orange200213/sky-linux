# M15-T4-A · BU27030 环境光有限时长采样

Gemini 仅离线开发。读 docs/workflow/OPERATOR-HANDOFF.md §0、§2，docs/m15-sensors/PLAN.md、T1-R5-DESIGN.md、T2-DESIGN.md 和 docs/workflow/reviews/M15-T3-review.md。仓库 D:\redmi125g，WSL debian-trixie，目标 Debian arm64 #93。

## 目标与证据

T3 已通过。T4 分开做光感与磁场，本轮只做 ambient_light。R5 确认唯一 rohm_bu27030，VENDOR Rohm、AVAILABLE=true、STREAM_TYPE=ON_CHANGE，API 为 sns_ambient_light.proto，未返回 PHYSICAL_SENSOR。参考 out/tmp/m15-t1-r5/review/{parallel,A-attrs}.txt、out/tmp/m15-android/ 离线库和现有 QRTR 探针。不能直接沿用 BMA4xy 的 PHYSICAL_SENSOR 必填条件或 25 Hz 流式订阅。

## 交付

1. docs/m15-sensors/T4-A-DESIGN.md 与 tools/m15-ssc-als/ 独立工具、Makefile 和单测。静态核实本机适用的 on-change 请求、首事件、照度字段、单位、状态、时间基准、异常及取消路径，列出依据。先判明专用 ALS 事件与通用 SENSOR_EVENT 的区别。未证实协议不猜包；缺证时给出最小只读补采方案。
2. 默认帮助或离线回放。仅显式实机模式动态发现并核实唯一可用的目标，禁止硬编码 SUID。单客户端、单路、限时限量、无自动重试。处理初值、稳定光照无变化、批量事件、无关通知、坏包、异常值、DSP 时戳、远端错误、信号中止和释放确认。区分 ACK、收到数据、单位已证实和相对变化验证；不可把稳定期事件稀少认作固定采样率丢帧。
3. CSV 保留原始值、单位依据、状态、DSP 时间及主机单调时间。提供可由独立 SSH 给同一会话写入明暗动作标记的简单办法。离线分析三次遮挡及恢复的幅度、顺序、事件延迟与无响应；手工标记误差须注明。没有参考照度计时不宣称绝对精度。不得控制背光、设置阈值写入固件或修改校准。
4. host 与静态 AArch64 编译、模拟测试、readelf、SHA-256、git diff --check、status，输出 out/tmp/m15-t4-a/。测试正常、初值后静默、仅 ACK、截断、非有限值、时戳问题、错误、中止、无残留及三轮明暗模拟。给出可复制的 Operator 命令和停止条件。

## 上机安排

Operator 先查 /tmp/m15-r5-clean/m15-ssc-discovery --lookup ambient_light --attrs，再独立监看 dmesg，短测确认释放，用户配合在屏幕亮度固定、照明环境稳定时遮挡和移开各三次。未取得可靠读数时保留证据。新增 SMMU 故障、远端异常、taint 或释放失败立即停止。Gemini 不操作设备或执行 adb/SSH/fastboot，不修改既有工具、内核、DTS、rootfs、桌面和打包脚本，不分发厂商材料，不 commit/push。
