# M15-T2 · BMA4xy 加速度计有限时长采样

Gemini 离线开发任务。先读 docs/workflow/OPERATOR-HANDOFF.md §0、§2，docs/m15-sensors/PLAN.md、T1-R5-DESIGN.md 和 docs/workflow/reviews/M15-T1-r5-review.md。仓库 D:\redmi125g，WSL debian-trixie，目标 Debian arm64 / Linux 7.3.0-sky #93。

## 前提

R1 临时 DT + fastrpc.ko + R4 listener 在干净启动后约 22 秒启动，退出后仍能动态发现 accel。R5 证实 BOSCH bma4xy，AVAILABLE 和 PHYSICAL_SENSOR 均为 true，支持 25 Hz。既有现场优先直接使用，不重启 listener。只处理 accel。T2 不设桌面旋转、不碰背光或校准、不订阅其他类型。

## 交付

1. 新增 docs/m15-sensors/T2-DESIGN.md 与 tools/m15-ssc-accel/ 独立工具、构建脚本和模拟测试。复用已核验的 tools/m15-ssc-discovery/ 解析逻辑，保持 T1、R4、R5 工具行为不变。核实本机离线库、公开协议或可用源码中的配置、物理配置事件、三轴事件、时间基准、状态、错误和取消机制。写明出处、版本与证据。禁止猜测线协议或硬编码 SUID、端口、采样单位和轴映射。若证据不足，说明缺口并禁用相应实机动作。
2. 默认帮助或离线回放。显式实机参数才动态查询 accel，核对名称、可用性及物理标志；目标不唯一或不符时停止。仅允许 25 Hz，单会话有明确时限、总样本与内存上限、首帧及空闲超时，不自动重试。正确处理 ACK、批量事件、时间戳、流中错误、无关数据和设备消失。正常、异常、SIGINT/SIGTERM 均按已核实的协议释放本客户端资源，报告退出码。不能影响其他客户端或重启 ADSP。
3. 输出 CSV 和摘要。保留原始三轴、原始 DSP 时间戳、主机单调时间、精度状态及缺帧统计。单位与时钟换算需有证据并与实测交叉验证。给出有效样本数、首帧延迟、时间倒退/重复、频率、间隔分布、模长和各轴均值。分清批量送达与 DSP 采样时刻。暂不套用 Android orient，防止重复变换。
4. 提供离线六面分析，面朝上/下、左/右长边朝上、顶/底边朝上各稳定 5 秒，换面留缓冲。用重力模长约 9–11 m/s²、正反配对、主轴与符号验证方向。模拟测试涵盖批量、异常长度、非有限值、乱序、超时、错误、取消和六面，模拟数据明示。host 与静态 AArch64 -Wall -Wextra -Werror，产物 out/tmp/m15-t2/，给出 readelf、SHA-256、git diff --check、status 和准确命令。

## 后续由 Operator 验收

先以 /tmp/m15-r2/probe --lookup accel --timeout-ms 3000、/tmp/m15-r5-clean/m15-ssc-discovery --lookup accel --attrs 核实现场，再独立监看 dmesg。先单次短测验证首帧和退出，健康后做 30 秒静置、三次独立启停、用户配合的六面测试。验证释放不能仅凭进程结束，报告可观察证据与局限。任何新增 SMMU fault、远端异常、taint、退出失败或明显回归立即停止，不循环重试、不 rmmod。六面未测不能宣布方向验收通过。

Gemini 不执行 adb/SSH/fastboot，不动设备、内核缓存、DTS、rootfs、构建主线、现有探针或 M14，不读取 Android persist，不分发厂商材料，不 commit/push。回报实际离线证据、文件清单、限制和 Operator 命令。
