# M15-T4-B · QST QMC630x 三轴磁场采样与旋转验证

Gemini 负责离线设计、编码和自测。Operator 负责手机，用户配合改变姿态。工作区 `D:\redmi125g`，WSL `debian-trixie` 中为 `/mnt/d/redmi125g`。目标 Debian arm64、Linux 7.3.0-sky #93。请先读 `docs/workflow/OPERATOR-HANDOFF.md` §0、§2，`docs/m15-sensors/PLAN.md`、`T2-DESIGN.md`、`T4-A-DESIGN.md` 和 `docs/workflow/reviews/M15-T4-A-r1-review.md`。

## 本轮要回答的问题

当前 SSC 已初始化。T1 至 T3 及 T4-A 已验收。现在只订阅 `mag`，验证能否稳定取得三轴磁场、旋转时各轴是否发生可重复变化、单位和校准状态能确认到哪一步。航向、电子罗盘、融合、写校准、桌面集成均留待后续。

### 本机证据

- 最新只读属性在 `out/tmp/m15-t4-a-r1/review/mag-attrs.txt`，与 `out/tmp/m15-t1-r5/review/parallel.txt` 中干净启动后的 mag 属性一致。R5 的 A-attrs.txt 是另一初始化阶段，可能为空。运行时重新发现 QRTR 服务和唯一 mag SUID，不写死节点、端口、SUID、Android handle 或设备 ID。
- 实测 NAME=qmc630x，VENDOR=QST，TYPE=mag，AVAILABLE=true，PHYSICAL_SENSOR=true，STREAM_TYPE=0 (STREAMING)，API=sns_mag.proto。RATES 为 10、20、50、100 Hz，RANGES 为 [−3000, 3000]，RESOLUTIONS 为 0.1。首测请求 **20 Hz**，执行前核实当前属性支持。T2 的 25 Hz 和光感的 ON_CHANGE 不适用于此目标。
- 对照 `docs/m15-sensors/android-hal.txt`、`out/tmp/m15-android/` 下的 hal.txt、qmc630x.config、sensors/config、libsnsapi.so、libssc.so、sensors.ssc.so，必要时核对 `out/tmp/m15-t1/adsp/`。本机配置的 (+y,+x,−z) 可能已被 SSC 应用，先保留原轴，不重复映射。未加载 Android 工厂校准，不能仅靠属性、status 或场强推断已校准。

## 交付范围

新增 `docs/m15-sensors/T4-B-DESIGN.md` 和独立 `tools/m15-ssc-mag/`，含 C11 源码、Makefile、离线模拟测试、host 回放和静态 ARM64 `m15-ssc-mag`。构建输出放 `out/tmp/m15-t4-b/`。可参考 `tools/m15-ssc-accel/` 的动态发现、流式收发与释放，参考 `tools/m15-ssc-als/` 的标记及 CSV 校验。不要修改既有工具、证据目录、内核、DTS、rootfs、系统服务、桌面或打包脚本。

1. **先核证协议。** 在设计中列出本机二进制符号、偏移或源码、对应请求和事件字段、字节样例、单位换算及置信度。区分 mag、未校准输出、偏置和校准事件。查明 Android HAL 是否另做缩放、坐标变换或减偏置。未确认单位时保留原始值并标 UNKNOWN。若缺少安全构造订阅所需证据，列出最小只读补采项，避免猜包。不得另订阅 mag_cal、accel 或其他流。
2. **单路有界采集。** 默认帮助或离线，仅显式 `--live` 连接设备。单进程单客户端、一次订阅、无自动重试，限制时长、事件数、首包及流式空闲超时。校验目标属性、事务、来源和 SUID。区分 ACK、有效数据、可靠性、校准信息和方向验证。处理批量、无关通知、畸形包、非有限值、异常长度、时戳倒退或重复、长间隙、远端错误、DEL_SERVER 和 SIGINT/TERM。所有已订阅退出路径尝试 DISABLE、等待有界 ACK、排空、DEL_LOOKUP、close，逐项报告结果，释放失败不能报成功。
3. **可复核数据。** 版本化 CSV 记录原始 DSP ticks 与时基来源、主机单调时间、序号和批次、完整浮点数组与实际长度、状态、动作标记。区分真实零、未发送及未记录。不得将未知尾项命名为偏置或校准值。提供 `--replay-csv`、`--marker-file` 和离线分段分析。标记由独立 SSH 追加，使用主机单调时钟，写清轮询及落盘时机。报告初值延迟、实测速率、间隙、三轴静态噪声、分段中位数、轴间变化、模长和状态分布。缺轴、非有限、坏行、时间逆序、缺段或证据不足不得给出虚假 PASS。
4. **判定分层。** 依据本机协议解释 status，保留原始异常和低可靠事件供诊断。分别给出采样、相对三轴变化、单位和校准结论。报告可靠样本数及筛选规则。相对变化参考同次静置噪声和分辨率，提前说明稳态窗口、最少样本数、阈值及依据。避免单个异常峰值、简单非零判断或固定地磁模长决定通过。无有效校准证据时如实报告 UNKNOWN，禁止写入 persist、加载工厂校准或声称已获得准确航向。

## 离线自测与回报

用 `-std=c11 -O2 -Wall -Wextra -Werror` 编译 host 和静态 AArch64。模拟目标匹配与错误目标、请求编码、仅 ACK、批量事件、缺轴和非零尾项、异常状态和时序、远端错误及信号释放。回放测试至少覆盖静置、水平转动、倾斜翻面、回到初始姿态、恒值卡死、仅异常样本变化、缺标记和 CSV 损坏。用 SIMULATED 标识合成数据。回报变更文件、证据、局限、构建命令、单测、readelf、SHA-256、git diff --check、git status 和 Operator 可复制的命令。禁止访问设备、SSH、ADB、fastboot、调用真实节点、提交或推送，不复制厂商二进制、配置或实测 CSV 到仓库。

## Operator 后续实机流程，Gemini 不执行

1. 复用现有已初始化的 #93，先查 `/tmp/m15-r5-clean/m15-ssc-discovery --lookup mag --attrs --timeout-ms 3000`，独立监看内核日志。上传到独立临时目录核对 SHA-256。20 Hz 短采 5 秒，确认首帧、字段、状态、取消及退出，再做 30 秒静置基线。
2. 设计可容纳人工确认的有界会话，给出采集、写标记、停止和回放命令。手机远离磁吸配件、大块金属和扬声器。屏朝上平放，从听筒朝固定参考方向开始，原地水平依次转至 90°、180°、270°、回原位。再绕长边和短边分别倾转，最后回初始姿态。每个稳定姿态约 3–5 秒。用户确认稳定后再打标或给出明确的过渡段剔除办法。水平旋转主要验证平面变化，倾转补验第三轴。禁止用外加磁铁刺激。
3. 结束后独立回放，核查样本、动作和三轴统计、时间戳及释放，再复查设备健康。出现 SMMU fault、Oops、远端错误或重启、taint 异常、释放失败立即停止并保留日志。禁止自动重试、重启 ADSP 或卸载模块。
