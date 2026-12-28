# M15-T1-R4 设计文档：隔离 Registry 临时文件、`Outcome 4` 严格判定与拒绝风暴保护

## 1. 背景与 R3 真机复盘

在 M15-T1-R3 单次真机验证（`docs/workflow/reviews/M15-T1-r3-review.md`）中：
- **已验证通过**：
  - 结果 1（附着与注册）：`FASTRPC_IOCTL_INIT_ATTACH_SNS`（`1.652 ms`）、`adsp_listener_init2`（`0.744 ms`）、`remotectl_open("adsp_default_listener")`（`1.638 ms`）、`adsp_default_listener_register()`（`0.613 ms`）全部 `rc=0`；
  - 结果 2（接收远端请求）：收到 `2300` 次反向 RPC（`remotectl=1`，`apps_std=2299`，`unknown_mod=0`，`bad_requests=0`）；
  - 结果 3（配置与虚拟身份读取）：读取 `ro_cfg_opens=56`、`virt_id_opens=7`、`bytes_read=108780`，`sns_reg_version`（10 B）首次创建成功。
- **首个可复现阻塞点与 R3 工具缺陷**：
  1. `49.790 ms` 起固件在解析 JSON 后反复通过方法 19（`apps_std_fopen_env`）打开规范化路径 `/mnt/vendor/persist/sensors/registry/temp.json`（实机或经 `registry/../temp.json` 规范化），由于 R3 白名单在可写根层仅允许 `sns_reg_version`，触发 `1778` 次 `rc=39 (M15_AEE_ENOSUCH)`；
  2. R3 日志额度 `512` 行被 `417` 条重复拒绝迅速耗尽，后续请求无法逐条归因，且缺少进程内按拒绝次数自动止损机制；
  3. R3 将“任意 `writes > 0 && bytes_written > 0`”误判为 `OUTCOME_4=PASS`，实际上 `registry/` 下为 `0` 文件、`renames=0`，仅存在 `10 B` 的 `sns_reg_version`；
  4. 并行 3 次 `/tmp/m15-r2/probe --lookup accel --timeout-ms 3000` 均返回空响应（`timer=1`，`registry/accel/mag/ambient_light` 为空）。

本轮（`M15-T1-R4`）保持 FastRPC 线协议、单次附着策略及既有探针完全不变，仅迭代 `tools/m15-ssc-listener/` 与本文档。

---

## 2. 最小化文件边界扩展：仅允许精确 `temp.json`

### 2.1 白名单与路径分类细化
在 `m15_vfs_classify_path()` 中，将私有易失可写根 `/mnt/vendor/persist/sensors/registry`（映射到 `--volatile-dir`，强制位于 `/tmp/` 或 `/run/` 且与 `--ro-sensors-dir` 互斥）进一步拆分为明确类别：

| VFS 类别 | 允许的规范化路径 | 宿主机映射（经预打开 `dirfd` + `O_NOFOLLOW`） | 允许操作 |
|---|---|---|---|
| `M15_VFS_RW_DIR` | `/mnt/vendor/persist/sensors/registry`<br>`/mnt/vendor/persist/sensors/registry/registry` | `<volatile_dir>`<br>`<volatile_dir>/registry` | `stat`、`opendir`/`readdir`/`closedir`、只读 `fopen`、`mkdir`（已存在返 `EEXIST`） |
| `M15_VFS_RW_VERSION_FILE` | `/mnt/vendor/persist/sensors/registry/sns_reg_version` | `<volatile_dir>/sns_reg_version` | 读写、`stat`、`fileExists`、`fremove`（**禁止 `frename` 源或目标**） |
| **`M15_VFS_RW_TEMP_FILE`（R4 唯一新增）** | **`/mnt/vendor/persist/sensors/registry/temp.json`**（同时涵盖 `.../registry/../temp.json` 规范化结果） | **`<volatile_dir>/temp.json`** | 读写、截断、关闭、`stat`、`fileExists`、失败清理 `fremove`、**仅允许单向 `frename` 至 `M15_VFS_RW_GROUP_FILE`** |
| `M15_VFS_RW_GROUP_FILE` | `/mnt/vendor/persist/sensors/registry/registry/<单段组名>` | `<volatile_dir>/registry/<单段组名>` | 读写、截断、关闭、`stat`、`fileExists`、`fremove`、作为 `temp.json -> registry/<组名>` 或同目录组文件重命名目标 |

### 2.2 严格拒绝边界（不放宽）
- **绝不放开可写根任意文件或通配 `*.json`**：例如 `/mnt/vendor/persist/sensors/registry/other.json`、`temp2.json`、`file1`、`file2` 继续判定为 `M15_VFS_DENY`（`rc=39`）；
- **禁止反向重命名与越界重命名**：
  - 严禁 `registry/<组名> -> temp.json`（反向重命名，返 `EACCES`）；
  - 严禁 `temp.json -> sns_reg_version`、`sns_reg_version -> registry/<组名>`、`temp.json -> temp.json` 或任何跨沙箱/涉及只读区的 `frename`；
  - 允许 `temp.json -> registry/<组名>` 原子覆盖已存在的常规非符号链接组文件（先用 `fstatat(..., AT_SYMLINK_NOFOLLOW)` 校验源与已有目标均非符号链接、均非常规外类型）；
- **符号链接与配额**：
  - 对 `temp.json` 同样执行 `openat(vol_dirfd, "temp.json", ... | O_NOFOLLOW | O_CLOEXEC)` 及 `fstatat(..., AT_SYMLINK_NOFOLLOW)`；若 `<volatile_dir>/temp.json` 被预置为符号链接，全部读写/stat/rename/remove 均拒绝；
  - 核对 60 个真实离线 JSON（`out/tmp/m15-android/sensors/config/*.json`）共含约 `278` 个候选组定义；由于每个组可能反复创建并重命名 `temp.json`，将 `M15_VFS_MAX_CREATED_FILES` 设为 `1024`（单文件写上限 `256 KiB`，总写入上限 `8 MiB`，同时打开文件上限 `64`），既满足全部合法组复用 `temp.json`，又严格阻断失控写入。

---

## 3. 修正第 4 项（`Outcome 4`）验收判定

在 listener 退出汇总前，**使用受限的 `vol_dirfd` 与 `vol_reg_dirfd`** 执行一次只读终态巡检（`m15_vfs_inspect_final_state()`，通过 `fstatat(..., AT_SYMLINK_NOFOLLOW)` 与 `openat(vol_reg_dirfd, ".", O_DIRECTORY | O_NOFOLLOW)` 遍历，**绝不打开读取或打印任何文件内容**），分列输出以下独立字段：

1. **版本文件**：`version_present`（0/1）、`version_size`（字节）；
2. **临时文件残留**：`temp_present`（0/1）、`temp_size`（字节）；
3. **提交操作计数**：`temp_to_group_renames`、`group_renames_total`、`writes`、`bytes_written`、`removes_ok`；
4. **最终组文件统计**：`final_nonempty_group_files`（`registry/` 下常规非符号链接且 `st_size > 0` 的文件数）、`final_empty_group_files`（`st_size == 0` 的文件数）、`final_group_bytes_total`；
5. **关键组存在性（仅检查存在且非空）**：核查 `bma4_0_platform.config`、`bma4_0.accel.config`、`lis2hh12_0_platform.config`、`bu27030_0_platform.config`、`qmc630x_0_platform.config`、`mmc56x3x_0_platform.config`、`default_sensors.accel`、`sensors_registry`。

**严格判定规则**：
- 仅存在 `sns_reg_version`、仅残留 `temp.json`、仅有 `0 B` 空文件、写入后被删致最终 `final_nonempty_group_files == 0`、或仅靠 `writes > 0` 计数，**`OUTCOME_4_REGISTRY_GROUPS` 一律判 `FAIL`（不通过）**；
- 只有当终态巡检确认 `final_nonempty_group_files > 0` 时，`OUTCOME_4_REGISTRY_GROUPS` 才判 `PASS`；
- 明确分层区分三件事：
  - `OUTCOME_4_REGISTRY_GROUPS`（易失目录已有最终非空组文件）；
  - `OUTCOME_4B_KEY_GROUPS_READY`（核心 `accel`/`platform` 组文件存在且非空，分为 `PASS` / `PARTIAL` / `NONE`）；
  - `OUTCOME_5_ACCEL_SUID=CHECK_SEPARATELY_VIA_M15_SSC_PROBE`（必须以独立探针 3 次非空 `accel` SUID 为准，**绝不能用组文件数替代硬件验收**）。

---

## 4. 重复拒绝防淹没与进程内有界停机保护

### 4.1 区分两类错误（不再混淆启动缺失与策略拒绝）
- **`ALLOWLIST_ENOENT`**：访问已在白名单内的合法路径（如启动初期 `stat("/mnt/vendor/persist/sensors/registry/sns_reg_version")` 返回 `ENOENT=2`），文件尚未创建属于正常启动探测，**不计入沙箱策略拒绝，也不触发拒绝风暴停机**；
- **`SANDBOX_DENY`**：任何命中路径拒绝、符号链接拒绝、只读区写入/删除/重命名、反向重命名、配额超限、未知 `remotectl` 模块、被禁环境变量调用或畸形 `sbuf`/越界参数；
- **`OS_ERR`**：白名单路径上的其他非 `ENOENT` 系统调用错误。

### 4.2 按 `(op, norm_path, rc, class, mode)` 去重聚合日志
- 维护固定容量去重错误表（`64` 槽位，零动态内存风险）：
  - 每个新 `(op, norm_path, rc, class)` **首次出现时立即打印 `[FIRST]` 日志行**（绕过常规读写限频额度），对 `fopen`/`fopen_env`/`freopen` 附带受限消毒后的 `mode` 字符串（如 `mode=wb`，最多 4 字符，**绝不记录文件字节内容**）；
  - 同一错误键重复出现时仅递增计数并更新 `last_ms`，不在主日志刷屏（仅在命中风暴阈值或退出摘要时统一汇总全部去重条目：`count`、`first_ms`、`last_ms`、`class`、`op`、`path`、`mode`、`rc`）；
  - 保证即便某一路径反复失败，**后续出现的任何首个新错误依然能被完整记录，绝不被日志上限截断淹没**。

### 4.3 进程内有界拒绝风暴保护（不依赖 shell `grep`）
- 阈值（支持命令行覆盖及单测注入）：
  - 单一拒绝键重复上限 `--max-same-denial`（默认 `32`）；
  - 全会话沙箱策略拒绝总上限 `--max-total-denials`（默认 `128`）。
- 触发行为：
  1. 工作线程检测到任一阈值命中后，立即置位原子中止码 `M15_ABORT_DENIAL_STORM` 与 `stop_flag = true`，打印 `[DENIAL_STORM_STOP]` 事件行（含触发 `op`、`path`、`mode`、`rc`、`key_count`、`total_denials`）；
  2. 工作线程立即退出 `adsp_listener_next2` 循环（不再继续拉取请求），主线程在 `<= 100 ms` 轮询窗口内感知 `ws.exited`（若仍在阻塞则通过 `SIGUSR1` 唤醒），完成 `pthread_join` → `remotectl_close` → `close(fd)` 并输出完整去重错误汇总表与 5 项终态摘要；
  3. 进程返回**明确的非零失败退出码 `4`（`M15_EXIT_DENIAL_STORM`）**（区别于 `0` 正常退出、`1` 运行/附着错误、`2` 参数或沙箱初始化错误）。

---

## 5. 固件跨次运行缓存状态与诊断观察点

由于 R3 验收结束后设备保留了 R2 内核与当前运行中的 ADSP（未重启 ADSP，也严禁本工具自动重试或重启 ADSP），`sensors_pd` 内部的 `sns_registry_sensor.c` 在上次收到 `SSCRPCD UP` → 创建 `sns_reg_version` → 写入 `temp.json` 全部失败 → 收到 `SSCRPCD DN` 后，**可能已在 DSP 内存中缓存了部分初始化状态**（例如已置位内部初始化完成/失败标志，导致第二次 `SSCRPCD UP` 时不再完整重跑全量 JSON 解析）。

R4 上机后按以下观察点严格区分原因（均不得自动重试或重启 ADSP）：

| 实机现象 | 归因判定 | 后续动作 |
|---|---|---|
| `OUTCOME_1=PASS`，`OUTCOME_2=NONE` 或仅有 `remotectl_open`/`stat` 而 **0 次 `config/*.json` 打开**，`SANDBOX_DENIALS=0`，`dmesg` 无异常 | **固件缓存了上次中断状态，未重新发起 Registry 解析请求**（非本轮文件服务故障） | 留证回报；由 Operator 评估是否通过标准冷启动进入干净的 `#93` + R1 DT 后再做一次单次验证 |
| `OUTCOME_2=PASS`，`apps_std` 活跃请求，且日志出现首个 `[FIRST] class=SANDBOX_DENY`（或触发 `rc=4` 拒绝风暴停机） | **文件服务/沙箱策略新缺口**（日志直接给出精确 `op`、`path`、`mode`、`rc`） | 留证停机，按首个新错误定向补齐，不重试 |
| `OUTCOME_4=PASS`（`final_nonempty_group_files > 0`，且 `bma4_0*` 等关键组就绪），`SANDBOX_DENIALS=0`，但连续 3 次 `--lookup accel` 仍空 | **Registry 组已生成，阻塞转入硬件探测/总线/供电/DRI 层** | 留证停机，进入下一阶段硬件探测排查（不误判为通过） |
| `OUTCOME_4=PASS` + 关键组就绪 + 连续 3 次 `/tmp/m15-r2/probe --lookup accel --timeout-ms 3000` 均非空且 `dmesg` 无新增故障 | **Stage 3 / T1 达成** | 留证并评估进入 T2 |

---

## 6. Operator 实机验收与止损清单

1. **隔离暂存（空私有目录，不复用 R3 旧目录，不触碰真实 Android `persist`）**：
   ```sh
   rm -rf /tmp/m15-r4
   mkdir -p /tmp/m15-r4/ro/sensors/config /tmp/m15-r4/volatile
   chmod 700 /tmp/m15-r4/volatile
   # 拷贝 out/tmp/m15-t1-r4/m15-ssc-listener 与 out/tmp/m15-android/sensors/{sns_reg_config,config/*.json}
   # 将只读输入设为只读，并核对 SHA-256
   chmod 755 /tmp/m15-r4/m15-ssc-listener
   chmod 555 /tmp/m15-r4/ro/sensors /tmp/m15-r4/ro/sensors/config
   chmod 444 /tmp/m15-r4/ro/sensors/sns_reg_config /tmp/m15-r4/ro/sensors/config/*.json
   ```
2. **先执行默认离线干跑（不碰 `/dev/fastrpc-adsp`）**：
   ```sh
   /tmp/m15-r4/m15-ssc-listener \
     --ro-sensors-dir /tmp/m15-r4/ro/sensors \
     --volatile-dir /tmp/m15-r4/volatile
   ```
3. **单次受控运行 + 独立并行 SSH 探测**：
   - 记录基线 `dmesg`、`mount | grep -i persist`；
   - 启动单次 `--run-live --device /dev/fastrpc-adsp --ro-sensors-dir /tmp/m15-r4/ro/sensors --volatile-dir /tmp/m15-r4/volatile --duration-s 25`，重定向独立日志 `/tmp/m15-r4/listener.log`；
   - 确认 listener 仍活跃且 `registry/` 生成组文件后，在并行 SSH 中执行：
     - `/tmp/m15-r2/probe --lookup timer --timeout-ms 3000`
     - `/tmp/m15-r2/probe --lookup registry --timeout-ms 3000`
     - 连续 3 次 `/tmp/m15-r2/probe --lookup accel --timeout-ms 3000`
     - `/tmp/m15-r2/probe --lookup mag --timeout-ms 3000`
     - `/tmp/m15-r2/probe --lookup ambient_light --timeout-ms 3000`
   - 汇报 5 项独立结果、首个新错误（如有）、实际终态组文件数（`ls -la`，不打印内容）及进程退出码（`0` 正常 / `4` 拒绝风暴停机）。
4. **止损**：任何新增 SMMU fault、远端异常/SSR、路径逃逸告警、或进程触发 `exit=4` 拒绝风暴保护时，立即留证停止，不循环重试，清理 `/tmp/m15-r4`。
