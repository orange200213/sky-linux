# M15-T1 · 在现有 Debian 上发现 SSC 并查询 accel SUID

给 Gemini。先读 docs/m15-sensors/PLAN.md 和 docs/workflow/OPERATOR-HANDOFF.md §0、§2。仓库 D:\redmi125g，WSL debian-trixie 下 /mnt/d/redmi125g。基线 3e68bd5，SM4450 Redmi 12 5G，Linux 7.3.0-sky #93。仅做 T1，交付后由用户转回 Operator 实测。

## 本轮问题

保持内核、DTB、固件、rootfs 原样，能否从 Linux AF_QIPCRTR 找到 SNS_CLIENT_SVC 并取得 accel 的非空 SUID？第一阶段至少要能独立判断服务是否出现。Android 上已确认 bma4xy、BU27030、QMC630x，厂商库的 SNS_CLIENT_SVC 服务号为 400 (0x190)，Android QRTR v1 instance 0 node 5 port 18，同一节点有 service 66 v1 instance 74。Linux 尚未采样。不要硬编码端点、Android handle 或假定 Linux 需要启动 sscrpcd。

## 交付

1. 新增 docs/m15-sensors/T1-DESIGN.md。审查 tools/qrtrls.c、缓存树 /root/sky-build/linux-7.3-2d2255712702 下的 net/qrtr、qcom_pd_mapper.c 和实际 DTB。说明服务号、QRTR 原始 instance 与版本拆分、SUID lookup 请求与事件格式、来源文件/版本、授权和依赖。对比可复用开源 SSC 客户端与最小探针，选择能在现有系统离线运行的方案。指出 FastRPC、PD、registry 哪些是证据，哪些仍待上机。可用本机 out/tmp/m15-android/ 内资料，缺失时以 PLAN 为准，禁止把厂商二进制、配置和校准打包或提交。
2. 新增 tools/m15-ssc-probe.c（必要时拆分同前缀文件）及离线测试。输出 out/tmp/m15-t1/m15-ssc-probe 静态 AArch64，提供可复现构建命令。保留原 tools/qrtrls.c 供独立交叉检查。优先复用可靠实现，不能要求手机安装开发环境或加载 Android 库。
3. 命令接口如下。--list 仅作 QRTR 服务发现，打印全部端点、原始和解码后 instance、目标计数；区分内核结束标记、超时与系统错误。--lookup 自动重新发现服务，仅对匹配端点发只读 SUID 查询。--timeout-ms 为整次运行单调时钟期限，包括等待异步事件。无无限重试或常驻。

~~~sh
./m15-ssc-probe --list --timeout-ms 5000
./m15-ssc-probe --lookup accel --timeout-ms 8000
~~~

4. 查证 QMI 消息和 SSC protobuf 格式再实现。检查来源、长度、事务对应、QMI result/error，区分同步应答与异步事件，核对 datatype，打印所有匹配 SUID 的 high/low 64 位。正确处理未知字段、短包、过长 varint、无关通知和服务消失。只在 lookup 获得有效非空结果时打印 PASS。明确列出退出码，至少区分无服务、传输错误、超时、远端拒绝、解析失败和有效空列表。协议依据不足时交付可编译的发现工具和具体缺证清单，明确未完成 lookup，禁止猜包上机。
5. 离线自测包含模拟服务表（400 v1 instance 0、66 v1 instance 74、动态端口、无目标）、截断包、错误响应、只有 ACK、空列表和非空事件。host 编译 -Wall -Wextra -Werror，运行测试，交叉编译 aarch64-linux-gnu-gcc -O2 -static -Wall -Wextra -Werror，readelf 核对 AArch64 无 INTERP，报告 SHA-256、git diff --check、git status --short。测试构造数据明确标作模拟。

## Operator 回收后执行，Gemini 禁止执行

- 临时启动 #93，先记录 uname、remoteproc 名称和状态、相关内核日志、/dev/fastrpc*、实际 DT 和模块。检查 SSH、音频与充电基线。使用 /tmp 独立目录，不写系统配置。
- 编译并推送原 qrtrls（无参数全表，再查 0x190），与 --list 对照。记录开机时长，间隔 10 秒采三轮。注意旧工具可能将超时显示为 (end)，需看原始行。没有 400 则保存服务表与启动日志，按 PLAN 分支排查。
- 如有服务且协议经审查，运行 --lookup accel 三次，记录端点、QMI 状态、SUID、耗时、退出码与内核日志差异。三次成功且无 ADSP 异常才进入 T2。出现崩溃立即停测按手册取证。

## 边界与回报

Gemini 不碰 adb/SSH/fastboot，不操作设备，不改内核缓存、DTS、构建脚本、rootfs、桌面或 M14，不全量构建，不 commit/push。禁止 GPIO 探测、I²C 扫描、写 registry、订阅持续数据流、安装守护进程。只改上述交付文件。回报文件清单、协议依据、实际编译与测试结果、可直接复制的命令和预期输出、失败分支、未解决问题。区分离线通过与真机待验。
