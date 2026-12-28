# M15-T1-R5 · Registry 就绪后定位 accel 与 mag 空列表

Gemini 离线任务。先读 docs/workflow/OPERATOR-HANDOFF.md §0、§2，docs/m15-sensors/PLAN.md、T1-DESIGN.md、T1-R4-DESIGN.md 和 docs/workflow/reviews/M15-T1-r4-review.md。工作区 D:\redmi125g，WSL debian-trixie，Linux 7.3.0-sky #93 + R1 临时 DT + fastrpc.ko。

## 目标

以 BMA4xy 加速度为优先，用 QMC630x 磁场和已可发现的光感交叉验证。R4 沿用 R3 中断后的同一次启动，25 秒内生成 182 个非空组，策略拒绝 0。registry 和 ambient_light 在运行中及退出后均非空。accel 三连与后续查询、mag 仍为空。当前只证明光感 SUID 可见，未确认器件属性与采样。不要直接归因于硬件、校准或 IRQ。

## 输入与交付

1. 新增 docs/m15-sensors/T1-R5-DESIGN.md。核对 out/tmp/m15-t1-r4/review/ 下 listener.log、parallel.txt、late.txt、health.txt、delayed.txt、final-names.txt、group-diff.txt，Android 文件名清单 out/tmp/m15-t1-r1/registry-names.txt、out/tmp/m15-android/sensors/config/ 及本机 adsp 分段。列出每条假设的支持证据、反证和最小区分实验。解释 7/8 与 181 个同名项的局限，核实 sensors_registry、.mcps、缺少的默认校准组及 R3 残留状态是否可能影响发现。禁止用伪造校准补齐文件数。
2. 审计 tools/m15-ssc-probe.c 的 datatype、default_only、register_updates、空事件与异步时序。核对 ravelin_default_sensors.json 中 accel/mag 与 ambient_light 的属性筛选差异、实际可见名称和硬件依赖。区分启动时序、注册/可用性过滤、依赖服务、SSC 侧供电和总线探测。Android 配置里 BMA4 bus_instance=1，QMC630x 与 BU27030 均为 2；这些值不能当作 AP 总线号。interrupt 为空本身不证明 IRQ 异常。
3. 保留已验收的 listener 及 T1 探针。交付独立的 tools/m15-ssc-discovery/ 诊断工具、单测及构建说明，产物到 out/tmp/m15-t1-r5/。优先复用 T1 已验证的线协议，做有界只读发现，记录首次与后续事件、时间、datatype、SUID 和返回码，不把 ACK 当结果。对已发现的 ambient_light 核实标准属性请求的依据，若协议可证则读 name/vendor/type/available 等属性作为对照。未知协议不得猜包。若只需现有探针，提供有界编排脚本和可复现的离线分析器。禁止订阅持续数据、改 Registry、放宽文件权限或发送任意 RPC。
4. 提供模拟非空、有效空列表、延迟出现、超时、无关事件与退出清理用例，host 测试、适用时静态 AArch64 编译、readelf 和 SHA-256。明确哪些为离线推断，哪些待 Operator 验证。

## 下一步只由 Operator 上机

先复查当前启动残留的 timer/registry/ambient_light 与 accel、mag。设计一次干净启动对照，使用同一 R1 DT、同一模块、同一 R4 listener 和全新空 tmpfs，跳过 R3，保持其他变量不变。按基线、组生成后、运行中、退出后分别对照原探针与新诊断；原探针 accel 连续三次非空且系统健康才评估 T2。若固件出现异常立即停止并留证。不得自动重试或单独重启 ADSP。

Gemini 不运行 SSH/ADB/fastboot，不触碰设备、GPIO、AP 总线、真实 persist、内核树、DTS、rootfs 或 M14，不分发厂商材料，不 commit/push。回报证据、诊断工具、离线结果、准确命令及建议执行顺序。
