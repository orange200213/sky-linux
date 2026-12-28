# M15-T1-R2 · FastRPC Stage 2 传感器 PD 附着

Gemini 仅离线开发。先读 docs/workflow/OPERATOR-HANDOFF.md §0、§2，docs/workflow/reviews/M15-T1-r1-review.md 和 docs/m15-sensors/T1-R1-DESIGN.md。仓库 D:\redmi125g，WSL debian-trixie，内核 /root/sky-build/linux-7.3-2d2255712702。

## 问题

#93 + 临时 DT + fastrpc.ko 已通过 Stage 1，/dev/fastrpc-adsp root 0600，三个 CB 已绑定，timer 非空，accel 为空。仅验证能否从主线接口附着 sensors PD，不运行 listener，不提供文件，不进入 T2。

## 交付

1. docs/m15-sensors/T1-R2-DESIGN.md。核对 out/tmp/m15-t1-r1/ 的 sscrpcd-init.txt、sscrpcd-log.txt、sscrpcd、libadsprpc.so、libadsp_default_listener.so、libssc_default_listener.so 和内核 drivers/misc/fastrpc.c、include/uapi/misc/fastrpc.h。追踪 Android 的 createstaticpd:sensorspd 如何选择实际操作，区分字符串、用户态分支、下游 ABI 和主线 ioctl。记录证据位置、缺口及反证。分析主线 INIT_ATTACH_SNS 的 pd、内存映射、超时与 close 清理；核对原厂 IOVA 窗口与主线差异对首次调用的影响。
2. tools/m15-fastrpc-attach.c 与模拟测试。默认只做参数检查或帮助；显式 --open-only 做打开关闭对照，--attach-sns 才允许只调用一次主线 FASTRPC_IOCTL_INIT_ATTACH_SNS。固定 /dev/fastrpc-adsp，核实字符设备，记录阶段、单调耗时、原始返回值、errno、close 结果和明确退出码。可选有上限的短暂持有供 Operator 并行检查。禁止自动重试、回退到其他 ioctl、root PD、CREATE_STATIC、共享堆分配实验、手动 SCM 操作或启动常驻服务。若审计不支持安全附着，交付 open-only 与证据缺口，明确禁止执行附着。
3. 说明阻塞调用的实际超时边界，用户态 timeout 不能保证打断 D 状态。不得制造重复挂起任务。测试打开失败、ioctl 失败、异常正返回、超时、成功关闭及参数边界。host 和静态 AArch64 -Wall -Wextra -Werror，使用匹配 #93 的 UAPI，给出构建命令、模拟结果、readelf、SHA-256、git diff --check。二进制放 out/tmp/m15-t1-r2/。

## Operator 验收安排

先复核设备状态、镜像、模块与 timer 基线，独立 SSH 留存 dmesg，再 open-only，健康后才决定是否单次 attach。成功要求调用与关闭成功，无远端重启、SMMU fault、长阻塞、音频或网络回归。复查 timer、registry、accel，空列表不否定附着成功。出现异常立即停止，不重试，不 rmmod；崩溃按手册保全 pstore。Stage 3 文件服务另发任务。

Gemini 禁止接触设备、改内核树、正式 DTS、打包脚本、rootfs 或 M14，不提交或推送，不分发厂商材料。回报证据、风险、文件清单、实测命令与建议执行顺序。只声称离线结果。
