# M15-T1-R1 · 定位 SSC 物理传感器未枚举的原因

Gemini 独立离线任务。先读 docs/workflow/OPERATOR-HANDOFF.md §0、§2、docs/m15-sensors/{PLAN,T1-DESIGN}.md 和 docs/workflow/reviews/M15-T1-review.md。工作区 D:\redmi125g，WSL debian-trixie，缓存 /root/sky-build/linux-7.3-2d2255712702。基线 #93。Operator 已验证 QRTR 400 v1、QMI 和事件解析可用，timer 有值，accel 七次为空，mag、ambient_light、registry 也为空。暂不开发 T2。

## 问题和材料

找到从 SSC 初始化到 bma4xy 发布 accel SUID 的第一个可验证缺口，并给出最小单变量实验。不要先假定 registry 必须对外可见，或 FastRPC 一定是根因。

- 本机 out/tmp/m15-t1/ 有实测 txt 和从 Linux 只读取回的 adsp/adsp.*，先查 firmware-hints.txt 与 adsp.b20。out/tmp/m15-android/ 有 sensors/sns_reg_config、sensors/config、平台 *.config、sscrpcd.rc、libsns_registry_skel.so、libsnsapi.so 等。仅离线分析，不复制到交付目录。
- 实机有 fastrpcglink-apps-dsp RPMsg 设备，无 of_node、driver、/dev/fastrpc*。缓存配置 QCOM_FASTRPC=m，主线驱动依赖 DT label，支持 INIT_ATTACH_SNS。Android sscrpcd sensorspd 打开 secure 节点。不得把服务 66 实例 74 当作 registry 已就绪。

## 要交付的工作

1. 新增 docs/m15-sensors/T1-R1-DESIGN.md。沿固件和本机配置追踪 registry 初始化、属性/文件读取、板型选择、BMA4 注册和可见性。区分固件内置、远端文件服务、FastRPC reverse RPC 和其他可能机制。列证据位置、推断、反证办法。解释 /system/etc/sensors 与 /vendor/etc/sensors 路径差异，检查 soc_id=568、QRD 等条件。若缺资料，列出最少的 Android 只读采集清单。
2. 对照当前内核 drivers/misc/fastrpc.c、UAPI、DT binding、SM4450 DTS 与仓库可用原厂资料。核对通道匹配、domain、context bank、IOMMU SID、内存、权限、模块与 listener 需求。区分创建节点、附着 sensors PD、实际提供文件三个阶段。不能照抄其他 SoC 的 SID、保留内存或权限设置。
3. 提供可复现的离线检查脚本 tools/m15-ssc-registry-check.py，输入上述本机目录，报告固件与配置线索、匹配和未知条件、缺失项；不得伪造板型、校准或写 persist。附正常、缺文件、条件不符测试及实测输出摘要。若证据指向其他明确缺口，给出针对该缺口的等价离线验证。
4. 给出首个 A/B 实验的准确命令、前置条件、成功和停止条件、回退步骤。若已能用本机资料完整证明 DT 所需资源，可附独立候选 DTS diff 到 out/tmp/m15-t1-r1/，仅在隔离副本验证。证据不足则列缺口，不猜参数。**本轮不改内核主树、正式补丁序列、镜像或 rootfs。**

Operator 后续仍以原探针复测 timer、registry、accel、mag、ambient_light。仅当 accel 三次有非空 SUID 且音频、充电、Wi-Fi 和 ADSP 正常后进入 T2。仅有 /dev 节点不算通过。

Gemini 不操作设备，不运行 adb/SSH/fastboot，不触及 GPIO、AP 总线、persist 或共享 ADSP，不全量构建，不 commit/push。回报文件、验证命令和结果、根因置信度、下一项单变量实验。只报告实际完成的离线验证。
