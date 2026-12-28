# M15-T3 · BMA4xy 四向判断、防抖滞回与旋转锁定设计

- **基线**：M15-T2 真机验收通过（25 Hz BMA4xy 采样、30 秒静置、三次启停与六面方向全部通过），Linux `7.3.0-sky #93` + R1 临时 DT + `fastrpc.ko` + 已初始化的 SSC
- **目标**：在 `tools/m15-ssc-orientation/` 交付实时采样与 CSV 回放**共用同一状态机**的四向方向判定与旋转锁定工具，输出稳定、带时间戳的物理上边变更事件（`top`、`bottom`、`left`、`right`，初始 `unknown`），为后续 T5 桌面/触控适配提供干净输入
- **边界声明**：本轮不绑定桌面旋转角度（0°/90°/180°/270°），不修改屏幕、触控、Xfce、niri、D-Bus 或 systemd 配置；保留已验收的 T1/R4/R5/T2 工具不变；不提交本地 CSV；不重复应用 Android `orient`；不硬编码静态校准偏移；不操作设备、不动内核/DTS/rootfs/M14、不 `commit/push`。

---

## 1. T2 真实数据分布与物理上边定义

直接统计本机 `out/tmp/m15-t2/review/` 中全部 7 份真实采样 CSV（25.18 Hz，`19.2 MHz` QTimer，全部 `status=3`），得到以下实测分布（单位 $\text{m/s}^2$，未二次套用 Android `orient`）：

| 实测文件 | 样本数 | 模长 $|\mathbf{a}|$ 范围 ($\text{m/s}^2$) | 相对竖直面倾角 $\phi = \text{atan2}(|a_z|, \sqrt{a_x^2+a_y^2})$ | 平面投影占比 $\sqrt{a_x^2+a_y^2}/|\mathbf{a}|$ | 偏离主轴角 $\delta$ | 物理上边名（T3 规范） |
|---|---:|---|---|---|---|---|
| `static30s.csv`（屏朝上） | 747 | `[9.466, 9.542]` | `[88.3°, 88.5°]` | `[0.027, 0.030]` | `[24.8°, 31.1°]` | 平放（`+Z`，保持原方向） |
| `face_up.csv`（屏朝上） | 193 | `[9.471, 9.547]` | `[88.3°, 88.4°]` | `[0.027, 0.030]` | `[24.8°, 30.1°]` | 平放（`+Z`，保持原方向） |
| `face_down.csv`（背盖朝上） | 193 | `[10.301, 10.397]` | `[88.9°, 89.1°]` | `[0.016, 0.019]` | `[29.9°, 38.2°]` | 平放（`-Z`，保持原方向） |
| `face_top.csv`（听筒朝上） | 193 | `[9.733, 10.045]` | `[0.8°, 3.4°]` | `[0.998, 1.000]` | `[0.4°, 2.5°]` | **`top`**（`+Y`） |
| `face_bottom.csv`（充电口朝上） | 193 | `[9.326, 10.241]` | `[4.8°, 8.5°]` | `[0.989, 0.997]` | `[0.1°, 7.3°]` | **`bottom`**（`-Y`） |
| `face_left.csv`（左长边朝上） | 193 | `[9.915, 9.997]` | `[0.0°, 1.7°]` | `[1.000, 1.000]` | `[0.8°, 1.0°]` | **`left`**（`-X`） |
| `face_right.csv`（右长边朝上） | 193 | `[9.511, 9.603]` | `[3.3°, 4.7°]` | `[0.997, 0.998]` | `[0.3°, 0.4°]` | **`right`**（`+X`） |

> **关键观察**：
> 1. 屏幕正反平放的 Z 模长存在约 $0.85\text{ m/s}^2$ 的静态不对称（`+9.52` vs `-10.37`），`face_bottom` 手持时模长在 `[9.326, 10.241]` 波动且带约 `8.5°` 倾角。因此算法**仅依赖重力占比、倾角滞回、XY 象限死区与时间稳定窗**，绝不写死静态零偏校准值。
> 2. 四向输出严格采用物理上边名：`top` (`+Y`)、`bottom` (`-Y`)、`left` (`-X`)、`right` (`+X`)，初始未确认态为 `unknown`，不提前耦合任何桌面旋转角度定义。

---

## 2. 状态机与阈值设计（实时与回放完全共用）

状态机核心为 `m15_orient_feed()`（位于 `tools/m15-ssc-orientation/m15_orient_sm.c`），以单调 DSP 时间戳 `dsp_ts_ticks`（由 `tick_hz` 换算毫秒）驱动，**实时流与 CSV 回放逐字节执行同一段逻辑**。

### 2.1 输入校验与异常过滤流水线（按序执行）

每一帧输入样本 $(t_{\text{dsp}}, t_{\text{host}}, \text{status}, a_x, a_y, a_z)$ 按以下顺序处理：

| 阶段 | 判定条件（默认阈值） | 动作与计数 | 依据 |
|---|---|---|---|
| 1. 数值有限性 | `!isfinite(ax \|\| ay \|\| az)` | 拒绝（`reject_nonfinite`），清除陈旧候选，保持原方向 | 防 `NaN`/`Inf` 污染 |
| 2. 精度状态 | `status < min_status`（默认 `min_status=1`，拒绝 `0=UNRELIABLE`） | 拒绝（`reject_unreliable`），清除陈旧候选，保持原方向 | T2 实测有效样本全部 `status=3` |
| 3. 时间戳单调性 | 已有前帧且 `dsp_ts <= last_valid_ts` | 拒绝（`reject_ts_nonmono`），清除陈旧候选，不推进 `last_valid_ts` | 防倒退/重复时间戳制造假稳定时间 |
| 4. 长间隙检测 | 已有前帧且 $\Delta t_{\text{dsp}} > 250\text{ ms}$（约 6 帧 25 Hz 间隔） | 记 `gap_resets++`，**立即清除陈旧候选**，保持原方向；本帧作为新稳定窗起点重新评估 | 防止短暂数据中断被算作连续稳定；T2 实测最大正常间隔 `39.74 ms`，250 ms 留有 >6× 裕度 |
| 5. 旋转锁定门 | `locked == true` | 记 `reject_locked++`，清除任何候选，**不输出新方向**，保持原方向 | 满足锁定冻结语义 |
| 6. 动态加速度门 | $|\mathbf{a}| < 7.5$ 或 $|\mathbf{a}| > 12.5\text{ m/s}^2$ | 拒绝（`reject_dyn_accel`），清除陈旧候选，保持原方向 | 实测静态范围 `[9.33, 10.40]`，允许 Z 静态不对称与轻微手抖，过滤急加速/甩动/跌落 |
| 7. 平放滞回门 | 令 $\phi = \text{atan2}(|a_z|, \sqrt{a_x^2+a_y^2})$：<br>- 若当前非平放：$\phi \ge 65^\circ$（$xy/g \le 0.423$）进入平放；<br>- 若当前平放或 `current == unknown`：需 $\phi \le 55^\circ$（$xy/g \ge 0.574$）才退出平放进入竖立判定 | 平放时记 `reject_flat++`，清除陈旧候选，保持原方向 | 实测平放 `88.3°–89.1°`，竖立 `0°–8.5°`；`10°` 滞回死区避免仰卧/倾斜边界抖动，且平放冷启动保持 `unknown` |
| 8. XY 四向与对角滞回门 | 令 $\delta = \text{atan2}(\min(|a_x|,|a_y|), \max(|a_x|,|a_y|)) \in [0^\circ, 45^\circ]$，主轴对应候选 $C \in \{\text{top, bottom, left, right}\}$：<br>- **新候选进入锥**：$\delta \le 30^\circ$（距 $45^\circ$ 对角线至少留 $15^\circ$ 裕度）；<br>- **原方向保持锥**：若 $C == \text{current}$ 且 $\delta \le 40^\circ$，视为仍处于当前方向（清除其他候选）；<br>- 其余落在 $(30^\circ, 45^\circ]$ 的对角区间 | 对角区记 `reject_diagonal++`，**清除陈旧候选**，保持原方向 | 实测四边 $\delta \le 7.3^\circ$；`30°` 进入锥 + `40°` 保持锥形成 `10°` 滞回，且横跨 $45^\circ$ 对角线总需跨越 `30°`（从 `top` 切到 `right` 需旋过 $60^\circ$），彻底消除对角线附近反复抖动误切 |
| 9. 基于时间的稳定窗 | 当 $C \neq \text{current}$：<br>- 若 `pending != C`，重置候选起点 `cand_start_ts = dsp_ts`, `cand_samples = 1`；<br>- 若 `pending == C`，`cand_samples++`，计算 `held_ms = (dsp_ts - cand_start_ts) * 1000 / tick_hz`；<br>- 当 `held_ms >= stable_ms`（默认 **`700 ms`**，可配置 `300..3000 ms`）且 `cand_samples >= 3`：触发**唯一一次**切换事件，更新 `current = C`，清零候选 | 发射 1 条 `ORIENT_CHANGE`（记录 `from`, `to`, `latency_ms`, `dsp_ts`, `host_ns`, `cand_samples`） | 落在任务要求 `0.5–1.0 s` 中位；25 Hz 下约 18 帧连续达标才切换；每次稳定只发一次变更 |

### 2.2 旋转锁定 / 解锁与进程重启恢复

1. **实时脚本化控制（无 D-Bus/systemd 依赖）**：
   - **POSIX 信号**：`SIGUSR1` 立即锁定，`SIGUSR2` 立即解锁；`SIGINT`/`SIGTERM` 触发优雅退出（完整执行 T2 双层释放）。
   - **可选控制文件 `--lock-file <path>`**：每周期（~40 ms）读取首字符，`1`/`l`/`L` 视为锁定，`0`/`u`/`U` 或文件不存在视为解锁，便于任意 shell 脚本直接 `echo 1 > /tmp/m15-t3/lock` / `echo 0 > /tmp/m15-t3/lock` 控制。
   - **可选 `--pid-file <path>`**：启动写入 PID、退出自动清理，方便脚本向指定进程发 `kill -USR1` / `kill -USR2`。
2. **离线可重复锁定操作**：
   - `--lock-events "lock@3000,unlock@9000"` 按相对 DSP 毫秒时刻向同一状态机注入锁/解锁事件，完全可复现。
3. **解锁重累计语义**：
   - 锁定瞬间清除陈旧候选；锁定期间方向冻结且不发任何 `ORIENT_CHANGE`；解锁瞬间再次清零候选起点，**必须从解锁后的新有效样本重新累计满 `stable_ms`（默认 700 ms）才会切换**。
4. **进程重启恢复**：
   - 不持久化旧方向；每次重启均从 `unknown` 开始，动态发现 BMA4xy 并在约 `first_frame_ms (~370 ms) + stable_ms (700 ms) ≈ 1.1 s` 内从新样本重新确认当前方向。

---

## 3. 实时采集复用与安全边界

`tools/m15-ssc-orientation/` 完整复用 T2 已字节核证并实机验收的 SSC 通信路径（独立源码，不改动 `tools/m15-ssc-accel/`、`tools/m15-ssc-discovery/`、`tools/m15-ssc-listener/`、`tools/m15-ssc-probe.c`）：

- **默认安全模式**：无参数默认打印帮助并退出 `0`；**仅显式 `--live` 才打开 `AF_QIPCRTR`**。
- **单路 25 Hz 与严格门禁**：动态查询 `accel` 要求唯一 SUID（`count == 1`），核验 `NAME=="bma4xy"`、`VENDOR=="BOSCH"`、`TYPE=="accel"`、`AVAILABLE==true`、`PHYSICAL_SENSOR==true`、支持 `25 Hz`；不符立即停机（`rc=8`），无需第二路采样。
- **常驻 O(1) 内存与有界上限**：状态机实时流式消费样本不累积全量内存数组；强制时长上限 `--duration-ms`（默认 `30000`，允许 `1000..300000`）与总样本上限 `--max-samples`（默认 `10000`，允许 `10..20000`）、首帧超时与空闲超时，不自动重试。
- **双层释放**：正常到期、`SIGINT`/`SIGTERM`、流错误或超时均执行 `SNS_CLIENT_DISABLE_REQ (10)` + 有界 ACK 等待 + 静默排空 + `QRTR_CMD_DEL_LOOKUP` + `close()`，退出摘要如实打印全部释放计数与 `exit_code`。

---

## 4. 离线验证覆盖范围（真实六面 vs 模拟/拼接严格区分）

1. **真实 T2 硬件 CSV 独立回放**（`out/tmp/m15-t2/review/`，不入库）：
   - `face_up.csv`、`face_down.csv`、`static30s.csv`：期望 `changes=0`，终态保持 `unknown`（平放不误切）。
   - `face_top.csv` -> 仅 1 次 `unknown->top`；`face_bottom.csv` -> 仅 1 次 `unknown->bottom`；`face_left.csv` -> 仅 1 次 `unknown->left`；`face_right.csv` -> 仅 1 次 `unknown->right`，切换延迟约 `714 ms`（25.18 Hz 下 18 帧）。
2. **明确标注 `SIMULATED` / `SYNTHETIC_SPLICE` 的单测与场景验证**（绝不冒充实机连续旋转）：
   - 四向（`top`/`bottom`/`left`/`right`）各切换 3 次（共 12 次稳定切换，每次只发 1 条事件）；
   - 近对角线抖动（`35°–55°` 来回振荡）保持原方向 0 误切；
   - 平放（`85°`）旋转换边后保持原方向，重新竖起后经 700 ms 稳定切换；
   - 锁定期间换边 0 输出 -> 解锁后重新累计 700 ms 才切换；
   - 长间隙（>250 ms）清除陈旧候选不误切；
   - 动态加速度冲击（16 m/s² / 3 m/s²）、`status=0` 不可靠、`NaN`/异常长度、时间戳倒退/重复、截断/损坏 CSV 行处理；
   - 实时模拟 `SIGINT`/`SIGTERM`、`SIGUSR1`/`SIGUSR2`、目标不符门禁、`DISABLE_REQ` + `DEL_LOOKUP` + `close()` 清理。

---

## 5. Operator 上机验收流程与停止条件

> 先确认 R5 初始化环境仍在（无需重启 listener）；T3 不修改显示、触控、Xfce、niri、D-Bus 或 systemd；全程另开 SSH 监看 `dmesg -w`。发现任何新增 SMMU fault、ADSP 异常、内核 `taint != 0` 或退出异常立即停止并留证。

1. **现场核实与二进制哈希校验**：核查 `/tmp/m15-r2/probe --lookup accel --timeout-ms 3000`，上传 `out/tmp/m15-t3/m15-ssc-orientation` 到 `/tmp/m15-t3/m15-ssc-orientation` 并校验 SHA-256。
2. **短测释放与健康检查**：运行 4 秒 `--live --duration-ms 4000`，核对 `disable_ack=1`、`post_disable_trailing=0`、`del_lookup=1`、`sock_closed=1`、`rc=0` 及 `dmesg` 无异常。
3. **四边各三次 + 平放测试**：运行 `--live --duration-ms 90000 --stable-ms 700 --csv /tmp/m15-t3/live_4way.csv`，用户配合依次循环 `top -> left -> bottom -> right` 三轮（每边停留约 2 秒）并穿插两次平放（屏幕朝上/朝下各 ~3 秒），核对每次切换仅发 1 条事件、延迟在 `0.5–1.0 s`、平放期间 0 误切。
4. **在线锁定与解锁演示**：启动 `--live --duration-ms 45000 --pid-file /tmp/m15-t3/orient.pid --lock-file /tmp/m15-t3/lock --csv /tmp/m15-t3/live_lock.csv`；稳定识别当前边后执行 `echo 1 > /tmp/m15-t3/lock`（或 `kill -USR1 $(cat /tmp/m15-t3/orient.pid)`），用户换至另一边停留 >2 秒验证无输出；再执行 `echo 0 > /tmp/m15-t3/lock`（或 `kill -USR2 ...`），验证解锁后重新累计 ~0.7 s 才输出新方向。
5. **进程重启恢复验证**：退出后直接重新启动一次 4 秒 `--live`，核对从 `unknown` 在约 1.1 s 内重新确认当前边，且退出后系统健康、无残留进程。
