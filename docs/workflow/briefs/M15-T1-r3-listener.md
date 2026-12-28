# M15-T1-R3 · Stage 3 隔离传感器配置文件服务

Gemini 离线任务。先读 docs/workflow/OPERATOR-HANDOFF.md §0、§2，docs/workflow/reviews/M15-T1-r{1,2}-review.md，docs/m15-sensors/T1-R{1,2}-DESIGN.md。工作区 D:\redmi125g，WSL debian-trixie，缓存 /root/sky-build/linux-7.3-2d2255712702。

## 已知与目标

Linux #93 + R1 临时 DT 和 fastrpc.ko。R2 在 /dev/fastrpc-adsp 上仅一次 FASTRPC_IOCTL_INIT_ATTACH_SNS (0x5208) 成功，随后关闭。timer 正常，关闭后 accel、mag、ambient_light 和 registry 为空。Android sscrpcd 日志已证实 apps_std 打开 /vendor/etc/sensors/sns_reg_config、config/sky_bma4xy_first_0.json 及生成的 registry 文件。

本轮要在同一附着会话内接收来自传感器 PD 的文件请求，安全提供本机配置，让 Operator 能在 listener 存活期间独立查询 accel。分开报告附着、收到请求、读取真实配置、生成易失 registry 和非空 SUID 五个结果。不得将进程存活或出现文件当作传感器成功。

## 交付范围

1. 写 docs/m15-sensors/T1-R3-DESIGN.md。核实主线 INVOKE、listener 初始化、请求/应答、apps_std 与 property 路径、退出与再次启动条件。优先审查可复用开源实现，注明来源版本和许可，核实与本机固件和 #93 UAPI 的兼容性。证据取自 out/tmp/m15-t1-r1/ 的 sscrpcd-init.txt、sscrpcd-log.txt、soc.txt、用户态库，以及 out/tmp/m15-t1/adsp/。不得分发厂商库。若协议存在缺口，标注证据边界，先交可验证的最小安全步骤，不猜报文。
2. 在 tools/m15-ssc-listener/ 提供独立程序、构建命令和模拟测试，产物放 out/tmp/m15-t1-r3/。可用独立可复现的开源构建加补丁。默认离线校验，实机模式需显式参数。单进程单次附着，按需使用工作线程，禁止自动重试或切换 PD。无 CREATE_STATIC、ROOT_PD、手动 SCM、服务安装或全局挂载。提供可控时长、优雅退出、清理及超时处理，分析阻塞 INVOKE 与 close，禁止无限循环刷日志。日志只记操作、路径、长度、结果、时间，不打印数据内容。
3. 文件边界先于实机运行。独立只读输入来自 out/tmp/m15-android/sensors/ 的 sns_reg_config 和 config/*.json，给 Operator 暂存与核对命令。以 R1 的 soc0、boardid 原始实测和缺失属性为准，标明来源和文本格式。明确映射允许的文件及目录，所有生成物限全新私有 /run 或 /tmp 目录，禁止访问真实 Android persist、复制校准值、透传任意宿主路径或执行外部程序。处理路径越界、符号链接、重命名、句柄生命周期、长度溢出及总空间限制。不得直接运行具备任意文件访问能力的默认 listener。
4. 离线测试覆盖真实配置匹配、缺失属性、正常文件生命周期、越界/链接拒绝、无效请求、超时和退出。给出 host 测试及 AArch64 构建、readelf、依赖、SHA-256、git diff --check 和 status。说明协议实现的限制及首个可独立定位的失败点。禁止改已有 T1/R2 探针、内核、DT、rootfs 和打包脚本。

## Operator 执行，Gemini 禁止上机

设备复核后独立采集 dmesg，先验 timer 与 accel 基线。单次运行审查通过的隔离 listener，保持会话，在另一 SSH 内用 /tmp/m15-r2/probe --lookup accel --timeout-ms 5000 连测三次，对照 timer、registry、ambient_light、mag。记录启动时序、首个文件请求和退出后变化。若设备重启，先按 R1 恢复环境。新 SMMU fault、远端重启、异常路径访问、阻塞或音频/网络回归立即停止，不重试、不 rmmod，崩溃保全 pstore。仅在实机 accel 连续三次非空且系统健康后评估 T2。

Gemini 不操作 adb、SSH、fastboot 或设备，不碰缓存树、分区与真实 persist，不 commit/push。回报文件、离线证据、限制、Operator 可直接使用的命令和停止条件。
