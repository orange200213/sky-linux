# M15-T1-R4 · 隔离 Registry 临时文件与验收判定

Gemini 离线任务。先读 docs/workflow/OPERATOR-HANDOFF.md §0、§2、docs/workflow/reviews/M15-T1-r3-review.md 及 docs/m15-sensors/T1-R3-DESIGN.md。工作区 D:\redmi125g，WSL debian-trixie。Linux 7.3.0-sky #93 + R1 临时 DT，R2 已证实附着。R3 单次实机已完成，不得自行上机。

## 已知问题

查 out/tmp/m15-t1-r3/review/{listener.log,parallel.txt,replay.c,replay.txt}，备份在 backup/m15/t1-r3-registry/。2300 次请求，配置与身份文件已读。固件反复打开 /mnt/vendor/persist/sensors/registry/temp.json 返回 39，VFS 白名单只允许该层的 sns_reg_version，另有下一级 registry/<name>。1778 次拒绝，日志只保留前 512 行。仅版本文件 10 B，零 rename，工具错误报告第 4 项 PASS。运行中三次 accel 为空。

## 修改与交付

1. 只改 tools/m15-ssc-listener/ 和新增 docs/m15-sensors/T1-R4-DESIGN.md。保持 FastRPC 线协议、附着策略、原有探针不变。唯一新增的文件访问权限是规范化后可写根下精确的 temp.json，映射至私有 volatile/temp.json。允许同一隔离根下必要的写入、关闭、从该文件 rename 到 registry/<单段组名> 和失败清理。不要扩大到根目录任意文件、通配 JSON 或真实 persist。检查符号链接、越界、覆盖、配额和反向重命名限制。
2. 修正第 4 项。分列版本、临时文件、成功重命名、最终非空组文件数及关键组存在性。只有版本、残留 temp、空文件、写后删除或纯计数均不得通过。用受限目录 fd 检查最终文件，不打印内容。区分有组生成、关键组就绪与实际 SUID，不能用组文件数量代替硬件验收。
3. 防止重复拒绝淹没日志。按操作、规范化路径、结果汇总首例和计数，保留新错误及退出摘要，区分启动时文件尚不存在与白名单拒绝。对同一拒绝连续或密集重复设置有界停止条件并测试，及时唤醒等待线程，记录明确的失败退出码。诊断可记受限的 mode，不记数据内容。任何拒绝保护不能依赖 shell grep。
4. 离线回放原始路径与 registry/../temp.json，覆盖真实方法 19 → 写 → 关闭 → 方法 33 提交组文件，跨目录和多组复用、目标覆盖、失败回滚、仅版本文件、重复拒绝、越界与配额负例。不要假定固件一定采用该顺序。使用空私有输出目录及 out/tmp/m15-android/sensors/ 真实只读输入。重跑全量 host 测试，按 #93 UAPI 编译静态 AArch64，输出 out/tmp/m15-t1-r4/，提供命令、哈希、ELF、自测和 git diff --check。
5. 明确上次中断后固件可能缓存状态。给出区分未重新发起请求与文件服务失败的观察点。不得自动重试、重启 ADSP、触碰 Android persist、复用旧易失目录或复制校准值。Gemini 不执行 SSH/ADB/fastboot，不改内核缓存、DTS、rootfs、打包脚本或 M14，不提交推送。

## Operator 验收

单次受控 listener，独立日志与并行 SSH，比较基线和退出状态。使用 /tmp/m15-r2/probe --lookup accel --timeout-ms 3000，确认 listener 仍活跃并在生成组后连续三次查询，对照 timer、registry、mag、ambient_light。报告五项独立结果、首个新错误、实际组文件数和退出状态。任何新增 SMMU 故障、远端异常、路径逃逸或拒绝风暴均停止并留证，不循环重试。仅在 accel 三次非空且系统健康后评估 T2。
