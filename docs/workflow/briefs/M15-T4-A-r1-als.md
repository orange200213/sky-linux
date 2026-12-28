# M15-T4-A-R1 · 保留完整光感事件，修正离线误判

Gemini 仅离线开发。工作区 D:\redmi125g，WSL debian-trixie。先读 docs/workflow/OPERATOR-HANDOFF.md §0、§2，docs/workflow/reviews/M15-T4-A-review.md、docs/m15-sensors/T4-A-DESIGN.md。仅修改 tools/m15-ssc-als/ 及该设计文档。实机明暗 3/3 已过，保留原有发现、请求、时限及释放路径。不要操作设备、其他传感器、背光、校准、内核、rootfs 或桌面，不提交或推送。

## 现象与目标

1. 本机 #93 的 919 条原版事件均为 6 个 float。HAL 消费前 3 项不能推出恰好 3 项。参见 out/tmp/m15-t4-a/review/fields.txt，额外 29 条的后三项恰为零。修正设计文档，未知字段只按索引记录。支持 1..8 项，完整保留并逐项核验有限性，确保 float 回放精度，缺项与实测零可区分。版本化 CSV 兼容旧 v1，旧文件中缺失的尾项明确标为未记录，不补零。保留状态、DSP 和主机时戳及动作标记。
2. 复现 `--analyze-cycles out/tmp/m15-t4-a/review/synthetic-status0.csv --min-cycles 3` 仍报 PASS 的误判。保留 status 0..3 作诊断，只有 status=3 可提供基线、下降或恢复证据。每次须有遮挡前有效基线及对应窗口有效响应，不得借未来事件补基线。无有效数据、坏行或越界、时间倒退、缺失或乱序标记不能静默通过。区分回放来源、ACK、单位依据和相对变化，未证实的元数据勿报已验证。零分母改报不可计算，取消 999 倍占位。文档说明 marker 捕获和 CSV 落盘时机。

## 交付与验证

- 保留原有 5 组测试。新增 6/8 项含非零尾值回放、尾部 NaN/Inf、v1 缺列兼容、全不可靠及混合状态、仅不可靠样本造成下降或恢复、缺基线、异常时间及坏行的正反例。使用合成夹具，真实材料只读，不改写 review/ 或 backup/。
- 复编 host、静态 AArch64，记录测试、readelf、SHA-256、git diff --check 和 status。旧 cycles3.csv 仍应通过 3/3，synthetic-status0.csv 应非零退出。给 Operator 一条短测与回放命令核验新版完整六列及释放。保留已通过的实机动作证据，无需重做三轮，除非订阅逻辑改变或回放发现不一致。
