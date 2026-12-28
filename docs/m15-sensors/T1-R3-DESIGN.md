# M15-T1-R3 设计文档：隔离的 `apps_std` 文件服务与 SSC Registry 初始化

## 1. 阶段目标与边界

在 M15-T1-R2 真机验收中（`docs/workflow/reviews/M15-T1-r2-review.md`，提交 `7a8bf6d`），`7.3.0-sky #93` + R1 临时 DT + `fastrpc.ko` 已确认：
- `/dev/fastrpc-adsp` 上 `FASTRPC_IOCTL_INIT_ATTACH_SNS`（`_IO('R', 8)` = `0x5208`）稳定返回 `0`（耗时 `1.848 ms`）；
- `close(fd)` 返回 `0`（耗时 `1.652 ms`），无新增 SMMU fault，无 ADSP 远端重启；
- `m15-ssc-probe` 仅见 `timer`，`accel` / `mag` / `ambient_light` / `registry` 仍为空，因为 `sensors_pd` 尚未收到 `adsp_default_listener_register()` 的就绪信号，且尚未通过 FastRPC 反向调用（reverse-RPC）读取到配置并初始化 Registry。

本轮（Stage 3 / `M15-T1-R3`）交付：
1. 本文档（`docs/m15-sensors/T1-R3-DESIGN.md`）：完整核对主线 `FASTRPC_IOCTL_INVOKE` 机制、开源 `qualcomm/fastrpc` 复用审计、本机固件实测线协议、严格文件边界沙箱、5 项独立可观测结果分层、局限性与第一定位点、Operator 实机操作与止损回退命令。
2. 独立、严格沙箱化的 C11 实现与离线单测（`tools/m15-ssc-listener/`），编译产物输出到 `out/tmp/m15-t1-r3/`（默认仅离线校验，真机运行必须显式传 `--run-live`）。

**本轮严格禁止事项**：
- 不修改现有 T1（`m15-ssc-probe*`）、R1（`m15-ssc-registry-check.py`）、R2（`m15-fastrpc-attach*`）探针与脚本；
- 不修改 `/root/sky-build/linux-7.3-2d2255712702`、正式 `dts/sm4450-xiaomi-sky.dts`、rootfs、打包脚本或真实 Android `persist` 分区；
- 不分发厂商二进制或厂商配置文件，不伪造未采集的板级/校准参数；
- 禁止启动无限制的通用 `adsprpcd` / `sscrpcd` 或允许 `dlopen`、自动重试循环、PD 切换、`CREATE_STATIC`、`ROOT_PD` 或手动 SCM。

---

## 2. 开源实现复用审计（`qualcomm/fastrpc`）

### 2.1 来源与许可
- **上游仓库**：`https://github.com/qualcomm/fastrpc`（原 `quic/fastrpc`），许可证为 **BSD-3-Clause**。
- **核心对应组件**：
  - `src/listener_android.c` / `src/listener_buf.c`：`adsp_listener_init2`、`adsp_listener_next2`、`adsp_listener_invoke_get_in_bufs2`、`sbuf` 参数打包/解包；
  - `src/adsp_default_listener.c`：`adsp_default_listener_register()`；
  - `src/apps_std_imp.c`：反向 RPC 的 POSIX 文件/目录接口实现；
  - `inc/apps_std.idl` / `inc/adsp_listener.idl` / `inc/remotectl.idl`：QAIC 线协议定义。

### 2.2 兼容性核对与为何不直接运行上游 `adsprpcd` / `libadsprpc`
将上游 BSD-3-Clause 协议定义与本机离线材料（`out/tmp/m15-t1-r1/libadsprpc.so`、`libadsp_default_listener.so`、`out/tmp/m15-android/libsns_registry_skel.so`、`out/tmp/m15-t1/adsp/adsp.b*`）以及 `#93` 主线内核 UAPI（`/root/sky-build/linux-7.3-2d2255712702/include/uapi/misc/fastrpc.h`，SHA-256 `d4b65d7045d0fdabb3834db470eab563c6898c3bc00f969edd60e1e045459c9c`）逐项比对后，结论如下：

1. **线协议高度一致**：主线 `fastrpc.ko` 的 `FASTRPC_IOCTL_INVOKE`（`_IOWR('R', 3, struct fastrpc_invoke)`）与 `adsp_listener_init2` / `next2` / `get_in_bufs2` / `remotectl` / `apps_std` / `sns_registry` 的标量（`sc`）、静态句柄（`0` = `remotectl`，`3` = `adsp_listener`）及 `sbuf` 8 字节对齐规则完全一致。
2. **必须避免直接复用上游 `adsprpcd` 与 `apps_std_imp.c` 的原因**：
   - 上游 `apps_std_imp.c` 直接对 DSP 传入的任意路径执行 `fopen`/`remove`/`rename`/`mkdir`/`rmdir`/`setenv`/`unsetenv`，**无任何路径白名单、符号链接防逃逸或写入配额限制**，在真机验证阶段属于“无限制默认 listener”，违反最小权限原则；
   - 上游 `apps_remotectl` 收到未知模块名时会直接调用 `dlopen()` 加载宿主动态库；
   - 上游 `sscrpcd` 依赖 Android `libadsprpc.so` / `libcutils` / `property_get` 且带有无限重试循环（`out/tmp/m15-t1-r1/sscrpcd-init.txt` 可见开机 92 次重试）。
3. **本轮采用策略**：
   - 参考 `qualcomm/fastrpc`（BSD-3-Clause）公开协议定义，并以本机 `libadsprpc.so` / `libadsp_default_listener.so` / `libsns_registry_skel.so` 离线反汇编逐字节核对确认，**从零编写独立、无外部库依赖、严格沙箱化的静态 C11 实现（`tools/m15-ssc-listener/`）**，直接对接 `#93` 主线 `include/uapi/misc/fastrpc.h`。

---

## 3. 主线 `FASTRPC_IOCTL_INVOKE` 与完整线协议核对

### 3.1 主线内核 `drivers/misc/fastrpc.c` 行为（`#93`）
1. **结构体与 ioctl**（`include/uapi/misc/fastrpc.h`）：
   - `FASTRPC_IOCTL_INIT_ATTACH_SNS` = `_IO('R', 8)`（`0x00005208`），内核将 `fl->pd = SENSORS_PD (2)` 并发送 `FASTRPC_RMID_INIT_ATTACH_SNS`（`kernel = true`，不可中断 `D` 态，最长 `10 s` 超时）。
   - `FASTRPC_IOCTL_INVOKE` = `_IOWR('R', 3, struct fastrpc_invoke)`：
     ```c
     struct fastrpc_invoke_args {
         __u64 ptr;
         __u64 length;
         __s32 fd;
         __u32 reserved;
     };
     struct fastrpc_invoke {
         __u32 handle;
         __u32 sc;
         __u64 args; /* pointer to struct fastrpc_invoke_args[] */
     };
     ```
2. **阻塞、唤醒与退出语义（关键发现）**：
   - 在主线 `drivers/misc/fastrpc.c`（`fastrpc_invoke()` L1882）中，用户态发起的 `FASTRPC_IOCTL_INVOKE` 以 **`kernel = false`** 进入 `fastrpc_internal_invoke()`，最终调用 **`wait_for_completion_interruptible(&ctx->work)`**（L1329）。
   - 因此，阻塞在 `adsp_listener_next2` 上的工作线程处于**可中断睡眠（`S` 态）**而非 `D` 态！
   - 退出流程：主线程在 `--duration-s` 到期或收到 `SIGINT`/`SIGTERM` 时置位原子停止标志，向 listener 工作线程发送未设置 `SA_RESTART` 的 `SIGUSR1`（`pthread_kill`），内核立即以 `-ERESTARTSYS`（用户态见 `-1` / `errno == EINTR`）唤醒 `ioctl`。
   - **内核清理边界**：`fastrpc_internal_invoke()` 在 `-ERESTARTSYS` 返回时会将未完成 `ctx` 保留在 `fl->pending` 链表（`fastrpc.c` L1418-1425），并在主线程执行 `close(fd)` 时由 `fastrpc_user_free()` 统一释放、同时向 `SENSORS_PD` 发送 `FASTRPC_RMID_INIT_RELEASE`（触发固件内 `Received : SSCRPCD DN Signal`，最长 `10 s` 不可中断超时）。
   - **重入条件**：必须等待上一次进程的 `close(fd)` 完成且进程彻底退出后，才允许再次启动下一次单进程测试；严禁并发运行多个 listener 实例。

### 3.2 标量 `sc` 编码与 `sbuf` 参数封包
FastRPC 标量 `sc` 位域定义：
- `method = (sc >> 24) & 0x1f`（5 bit，范围 `0..31`；注意 `>= 31` 的扩展编号见 §3.4）
- `inbufs = (sc >> 16) & 0xff`
- `outbufs = (sc >> 8) & 0xff`
- `inhandles = (sc >> 4) & 0xf`
- `outhandles = sc & 0xf`

反汇编 `out/tmp/m15-t1-r1/libadsprpc.so`（`0x4501c..0x45254` 与 `0x4604c..0x4617c`）验证的 `sbuf` 规则：
- 若 `inhandles + outhandles != 0`，拒绝并返回 `AEE_EBADPARM (0x0e)`；
- **解包 `inBufs`**：
  - 对 `i = 0 .. inbufs - 1`：读 `uint32_t len`；若 `len > 0`，将当前偏移向上 8 字节对齐 `off = (off + 7) & ~7`，取 `pra[i] = { inBufs + off, len }` 并 `off += len`；若 `len == 0`，不对齐，设 `{ NULL, 0 }`。
  - 对 `j = 0 .. outbufs - 1`：顺序读 `uint32_t out_len`（4 字节，不对齐），记录 `pra[inbufs + j].len = out_len`。
- **打包 `outBufs`**：
  - 对 `j = 0 .. outbufs - 1`：写入 `uint32_t out_len`；若 `out_len > 0`，偏移向上 8 字节对齐并分配 `out_len` 字节供 handler 填充。
  - 若 handler 返回非 0 错误码，则下一次 `adsp_listener_next2` 回传 `prev_result = err`、`outBufsLen = 0`（`outBufs = NULL`）。

### 3.3 启动握手与主循环（单 fd、单进程、1 条工作线程）
1. `open("/dev/fastrpc-adsp", O_RDWR | O_CLOEXEC)` + `fstat` 校验字符设备；
2. `ioctl(fd, FASTRPC_IOCTL_INIT_ATTACH_SNS)`；
3. **`adsp_listener_init2`**（`libadsprpc.so` `0x44b20..0x44b50`）：
   - `handle = 3`（`FASTRPC_STATIC_HANDLE_LISTENER`），`sc = 0x03000000`（`method=3, in=0, out=0`），`args = NULL`。
4. **启动 1 条 listener 工作线程**，在注册默认 listener 之前进入 **`adsp_listener_next2`** 循环（`libadsprpc.so` `0x44e24..0x44ef8`）：
   - `handle = 3`，`sc = 0x04020200`（`method=4, in=2, out=2`）：
     - `args[0]` (`in`, `16 B`)：`{ u32 prev_ctx, i32 prev_result, u32 outBufsLen, u32 inBufsLen }`（首轮 `{0, -1, 0, cap}`）；
     - `args[1]` (`in`, `outBufsLen`)：上一轮响应的 `outBufs`；
     - `args[2]` (`out`, `16 B`)：`{ u32 ctx, u32 handle, u32 sc, u32 inBufsLenReq }`；
     - `args[3]` (`out`, `inBufsLen`)：本轮请求的 `inBufs`。
   - 若 `inBufsLenReq > inBufsLen`（且 `<= 4 MiB` 上限），扩容后调用 **`adsp_listener_invoke_get_in_bufs2`**（`libadsprpc.so` `0x45310..0x45360`）：
     - `handle = 3`，`sc = 0x05010200`（`method=5, in=1, out=2`）：
     - `args[0]` (`in`, `12 B`)：`{ u32 ctx, u32 offset, u32 rem }`；
     - `args[1]` (`out`, `4 B`)：`{ u32 req }`；
     - `args[2]` (`out`, `rem`)：`inBufs + offset`。
   - 若 `adsp_listener_next2` 返回 `0x2e`（`AEE_EEXPIRED` / `46`，见 `libadsprpc.so` `0x44e68`），检查停止标志；未要求停止则以 `{0, -1, 0, cap}` 继续下一次阻塞等待（无死循环刷屏）。
5. **主线程注册默认 listener**：
   - **`remotectl_open("adsp_default_listener")`**（`libadsprpc.so` `0x3def0..0x3df78`）：
     - `handle = 0`，`sc = 0x00020200`（`method=0, in=2, out=2`）；
     - `args[0]` (`in`, `8 B`)：`{ u32 name_len (22), u32 dlerr_max (255) }`；
     - `args[1]` (`in`, `22 B`)：`"adsp_default_listener\0"`；
     - `args[2]` (`out`, `8 B`)：`{ u32 out_handle, i32 dlerr }`；
     - `args[3]` (`out`, `255 B`)：`dlerrstr`。
   - **`adsp_default_listener_register()`**（`libadsp_default_listener.so` `0x12bc..0x12c8`）：
     - `handle = out_handle`，`sc = 0x00000000`（`method=0, in=0, out=0`），`args = NULL`。
     - 此调用触发 `adsp.b20` 中的 `Received : SSCRPCD UP Signal`，驱动 `sns_registry_sensor.c` 开始读取配置文件。

### 3.4 反向 RPC 分发核对（`apps_remotectl` / `apps_std` / `sns_registry`）

1. **`handle == 0`（`apps_remotectl_skel_invoke`，`libadsprpc.so` `0x5061c..0x50948`）**：
   - `method 0`（`open`, `in=2, out=2`）：仅静态映射 `"apps_std"`（或含 `apps_std` 的 URI）→ 虚拟句柄 `0x1001`，`"sns_registry"`（或含 `sns_registry` 的 URI）→ 虚拟句柄 `0x1002`；其余模块**严禁 `dlopen`**，记录模块名并返回 `AEE_EUNSUPPORTED (0x14)`。
   - `method 1`（`close`, `in=1, out=2`）：仅接受已分配虚拟句柄并置 `dlerr = 0`。

2. **`handle == 0x1002`（`libsns_registry_skel.so` `0x2064..0x2124`）**：
   - 仅支持 `method 0`（`sns_registry_get_property`, `in=2, out=1`）：
     - `in[0]`（`>= 8 B`）：`{ u32 name_len, u32 val_max_len }`（要求 `val_max_len >= 92`，`0x5c`）；
     - `in[1]`：以 `\0` 结尾的属性名；
     - `out[0]`：属性值输出缓冲区。
   - 依据 R1 真机 Android 离线调查，`persist.vendor.sensors.enable.property` 与 `persist.vendor.sensors.enable.property1` 均未设置；因此对属性查询写空字符串 `""` 并返回 `0`（不伪造任何属性值），同时日志记录属性名与空结果。

3. **`handle == 0x1001`（`apps_std_skel_invoke`，`libadsprpc.so` `0x46b94..0x4a898`，跳转表 `@ 0x383e`）**：
   - **关键核对（QAIC 扩展方法编号 `>= 31`）**：`sc` 方法字段仅 5 bit，因此 `apps_std_stat (31)`、`apps_std_ftrunc (32)`、`apps_std_frename (33)` 均在 `sc` 中编码 `method = 31 (0x1f)`，并在 `in[0]` 前 4 字节写入真实 `uint32_t ext_method`（`libadsprpc.so` `0x47ad4..0x47b04`）：
     - `ext == 31 (0x1f)` → `apps_std_stat`：`in[0] = { u32 31, u32 name_len }`, `in[1] = name`, `out[0] = apps_std_STAT (96 B)`；
     - `ext == 32 (0x20)` → `apps_std_ftrunc`：`in[0] = { u32 32, u32 sin, i32 offset }`；
     - `ext == 33 (0x21)` → `apps_std_frename`：`in[0] = { u32 33, u32 old_len, u32 new_len }`, `in[1] = old`, `in[2] = new`。
   - **已逐字节核对的 `apps_std_STAT`（96 字节，`0x4a7bc..0x4a894`）**：
     `u64 tsz (0)`, `u64 dev`, `u64 ino`, `u32 mode`, `u32 nlink`, `u64 rdev`, `u64 size`, `i64 atime`, `i64 atimensec`, `i64 mtime`, `i64 mtimensec`, `i64 ctime`, `i64 ctimensec`。
   - **已逐字节核对的 `apps_std_DIRENT`（264 字节，`0x487f8..0x48804` & `0x49be4..0x49bf8`）**：
     `i32 ino`, `char name[256]`, `i32 bEOF`（目录结束时 `bEOF = 1`，正常项 `bEOF = 0`）。
   - **目录句柄宽度**：`opendir (26)` / `closedir (27)` / `readdir (28)` 的 `dir` 句柄为 **`uint64_t`（8 字节）**（`0x4891c`、`0x46ce0`、`0x487f0`）。
   - **完整方法表（0..33）**：
     - 完整支持：`0 fopen`, `1 freopen`, `2 fflush`, `3 fclose`, `4 fread`, `5 fwrite`, `6 fgetpos`, `7 fsetpos`, `8 ftell`, `9 fseek`, `10 flen (u64)`, `11 rewind`, `12 feof`, `13 ferror`, `14 clearerr`, `15 print_string (限频不刷屏)`, `19 fopen_with_env (仅绝对路径走同一沙箱)`, `20 fgets`, `22 fileExists (u8)`, `23 fsync`, `24 fremove`, `25 fstat_size (u32)`, `26 opendir (u64)`, `27 closedir`, `28 readdir (264 B)`, `29 mkdir`, `30 rmdir`, `31 stat (96 B)`, `32 ftrunc`, `33 frename`。
     - 明确拒绝：`16 getenv`（返回 `AEE_ENOSUCH`，不泄露宿主环境变量）、`17 setenv`、`18 unsetenv`、`21 get_search_paths_with_env`（返回 `AEE_EUNSUPPORTED`）。

---

## 4. 严格文件边界沙箱设计

本实现在进入任何实机运行前强制完成沙箱配置校验，**绝不提供无限制通配文件访问**。

### 4.1 路径规范化与防逃逸规则
1. 路径必须以 `'/'` 开头、长度 `< 512`、无内嵌 `\0`。
2. 对路径做词法规范化（折叠 `//`、处理 `.` 和 `..`），**严禁规范化上溢 `/` 或逃逸允许根**。
   - **实测兼容点**：`out/tmp/m15-t1-r1/sscrpcd-log.txt` 实证 DSP 会打开 `/mnt/vendor/persist/sensors/registry/registry/../sns_reg_version`。词法规范化后得到 `/mnt/vendor/persist/sensors/registry/sns_reg_version`，恰好落在私有易失可写根 `/mnt/vendor/persist/sensors/registry` 内部（映射为 `<volatile_dir>/sns_reg_version`）；任何更深层的 `../..` 逃逸出该根后立即命中拒绝。
3. **内核级防符号链接**：所有宿主机文件与目录打开均经由预打开的根目录 `dirfd` 配合 `openat(..., O_NOFOLLOW | O_CLOEXEC)`（目录使用 `O_DIRECTORY | O_NOFOLLOW`）逐段访问；若目标或中间组件是符号链接，直接拒绝。
4. **参数校验**：`--volatile-dir` 必须为绝对路径，且**必须以 `/tmp/` 或 `/run/` 开头**，显式拒绝 `/mnt/`、`/vendor/`、`/persist/` 等真实分区路径，且拒绝 `--volatile-dir` 与 `--ro-sensors-dir` 相同或互为父子目录。

### 4.2 三类白名单边界

| 类别 | DSP 侧虚拟路径 | 宿主机映射 / 来源 | 权限 |
|---|---|---|---|
| **真实只读配置** | `/vendor/etc/sensors/sns_reg_config`<br>`/system/etc/sensors/sns_reg_config` | `<ro_sensors_dir>/sns_reg_config`（由 Operator 从 `out/tmp/m15-android/sensors/` 临时暂存） | 只读 |
| **真实只读 JSON** | `/vendor/etc/sensors/config`（目录）<br>`/vendor/etc/sensors/config/<单段文件名>`（及 `/system/etc/sensors/config*` 别名） | `<ro_sensors_dir>/config` 与 `<ro_sensors_dir>/config/<name>` | 只读 |
| **只读虚拟身份文件（7 个，纯内存）** | `/sys/devices/soc0/hw_platform` → `"QRD\n"`<br>`/sys/devices/soc0/platform_subtype` → `"QRD\n"`<br>`/sys/devices/soc0/platform_subtype_id` → `"0\n"`<br>`/sys/devices/soc0/platform_version` → `"65536\n"`<br>`/sys/devices/soc0/soc_id` → `"568\n"`<br>`/sys/devices/soc0/revision` → `"1.0\n"`<br>`/sys/firmware/devicetree/base/project-info/boardid` → `"S88029JA1\0"` | 严格来自 R1 实机采集（`out/tmp/m15-t1-r1/soc.txt` 与 `out/tmp/android-live.dts` 的 `project-info/boardid`），不伪造校准参数 | 只读 |
| **私有易失可写根** | `/mnt/vendor/persist/sensors/registry`（根）<br>`/mnt/vendor/persist/sensors/registry/sns_reg_version`<br>`/mnt/vendor/persist/sensors/registry/registry`（目录）<br>`/mnt/vendor/persist/sensors/registry/registry/<单段文件名>` | `<volatile_dir>`、`<volatile_dir>/sns_reg_version`、`<volatile_dir>/registry`、`<volatile_dir>/registry/<name>` | 读写（受配额约束） |

- 任何其他路径（包括 `/etc/*`、`/proc/*`、`/sys/*` 其他节点、真实 `/mnt/vendor/persist/*`、`/mnt/vendor/persist/sensors/registry/file1`、`/mnt/vendor/persist/sensors/registry/file2`、子目录逃逸、`frename` 跨边界）一律拒绝并返回 `AEE_ENOSUCH` / `EACCES`。

### 4.3 资源配额与日志约束
- 并发文件句柄上限：`64`；并发目录句柄上限：`16`；
- 单文件最大写入字节：`256 KiB`；单次会话累计写入上限：`8 MiB`；累计新建文件上限：`512`；单次 RPC 缓冲区上限：`4 MiB`；
- **日志内容约束**：仅输出时间戳、操作名、规范化前/后路径摘要、长度、结果码、耗时（ms）；**绝不打印文件内容、配置载荷或敏感字节**；对高频读/写操作汇总计数并限频，避免无限刷屏。

---

## 5. 五项独立可观测结果分层（严格区分）

真机验收报告**必须分别给出以下 5 项的独立结论，不得将“进程存活”或“生成了临时文件”等同于“传感器成功”**：

1. **结果 1（附着与注册）**：`FASTRPC_IOCTL_INIT_ATTACH_SNS` = `0`、`adsp_listener_init2` = `0`、`remotectl_open("adsp_default_listener")` = `0`、`adsp_default_listener_register()` = `0`。
2. **结果 2（收到 DSP 反向请求）**：listener 线程通过 `adsp_listener_next2` 收到至少 1 条来自 `sensors_pd` 的反向调用（如 `apps_remotectl open("apps_std")` / `apps_std_fopen` / `sns_registry_get_property`）。
3. **结果 3（真实配置与虚拟身份读取）**：listener 实际服务了 `/vendor/etc/sensors/sns_reg_config`、7 个虚拟身份文件以及 `/vendor/etc/sensors/config/*.json`（含 `sky_bma4xy_first_0.json` 等）。
4. **结果 4（易失 Registry 产物生成）**：在私有 `--volatile-dir` 内观测到 DSP 写入的新鲜文件（如 `sns_reg_version`、`registry/bma4_0*`、`registry/sensors_registry` 等），且真实 Android `persist` 分区全程未挂载、未触碰。
5. **结果 5（真实 `accel` SUID）**：在 listener 保持运行期间，另起终端执行未改动的 `m15-ssc-probe`（T1 原版探针），查询 `accel`（并同步记录 `registry`、`mag`、`ambient_light`、`timer`），观测是否返回**非空 `accel` SUID**。

---

## 6. 局限性与第一可独立定位失败点

### 6.1 已知局限性
1. **单次单会话设计**：不包含自动重连或崩溃拉起逻辑；若 ADSP 发生意外 SSR 或 `adsp_listener_next2` 返回致命错误，程序记录失败码并立即安全退出。
2. **未提供校准文件**：本轮不拷贝真实 Android `persist` 里的工厂校准值（`*.fac_cal*`），因此即使 `accel` SUID 成功上线，也只代表驱动完成 Registry 初始化与硬件探测，不代表已经过出厂校准。
3. **无外部模块动态加载**：若 `sensors_pd` 额外通过 `apps_remotectl` 请求 `apps_std` 和 `sns_registry` 之外的未知模块，沙箱会拒绝并明确打印该模块名（而非静默加载）。
4. **`sns_registry_get_property` 仅返回空值**：符合 R1 在本机实测两个 `persist.vendor.sensors.enable.property*` 均未设置的事实；若未来发现固件额外依赖其他非空属性，可通过 listener 日志直接观测到具体属性名。

### 6.2 第一可独立定位失败点（按执行顺序）
1. **失败点 A：`adsp_listener_init2` 返回非 0** → 说明主线 `fastrpc.ko` 的 `FASTRPC_IOCTL_INVOKE` 路径或 `handle=3` 静态监听通道在 `SENSORS_PD` 上存在差异（无需猜测 `apps_std`）。
2. **失败点 B：`remotectl_open("adsp_default_listener")` 返回 `0x200` 或非 0** → 说明 `sensors_pd` 内尚未启动 `adsp_default_listener` 服务（对比 Android 日志 `sscrpcd-log.txt` 中开机早期尚未就绪时返回 `0x200`；若等待 ADSP 启动稳定后仍持续 `0x200`，则定位在远端 `sensors_pd` 初始化前置条件）。
3. **失败点 C：`adsp_default_listener_register()` 成功，但 `adsp_listener_next2` 在 `--duration-s` 内 0 请求** → 说明 `SSCRPCD UP` 信号未送达 `sns_registry_sensor.c`，或 `sensors_pd` 仍在等待 PDR/其他守护状态。
4. **失败点 D：收到未知模块 `apps_remotectl open(<name>)` 或被拒路径 `DENY <op> <path>`** → 日志直接给出缺失的模块名或路径，无需猜测即可精准定位下一轮白名单或协议缺口。
5. **失败点 E：结果 1-4 全通但 `m15-ssc-probe` 中 `accel` 仍空** → 说明 Registry 虽已生成，但 BMA4xx/LIS2HH12 硬件探测本身（如 I2C/SPI/DRI GPIO/电源轨或 DT 配置）存在独立阻塞，可进入下一阶段硬件总线排查。

---

## 7. Operator 真机暂存、运行与核对命令

> R3 已完成单次实测，见 [验收记录](../workflow/reviews/M15-T1-r3-review.md)。以下为历史流程。temp.json 被拒，不能用写入版本文件判定 Registry 就绪，请等待 R4。

> 以下命令仅在已通过 R1/R2 验收的测试环境（`7.3.0-sky #93` + R1 临时 DT + `fastrpc.ko`）上由 Operator 执行；全过程不挂载、不读写任何 Android `persist` 分区。

### 7.1 暂存静态二进制与只读传感器配置（均为 `/tmp/m15-r3/` 易失目录）
```sh
# 1. 创建私有易失目录（每次测试前确保 volatile 为空目录）
umask 077
mkdir /tmp/m15-r3 || exit 1
mkdir -p /tmp/m15-r3/ro/sensors/config /tmp/m15-r3/volatile
chmod 700 /tmp/m15-r3/volatile

# 2. 拷贝本轮构建的静态二进制与离线真机配置（来自 out/tmp/m15-android/sensors/）
#   - /tmp/m15-r3/m15-ssc-listener   <- out/tmp/m15-t1-r3/m15-ssc-listener
#   - /tmp/m15-r3/ro/sensors/sns_reg_config
#   - /tmp/m15-r3/ro/sensors/config/*.json
chmod 755 /tmp/m15-r3/m15-ssc-listener
sha256sum /tmp/m15-r3/m15-ssc-listener
```

### 7.2 上机前离线自检（默认模式，不打开 `/dev/fastrpc-adsp`）
```sh
/tmp/m15-r3/m15-ssc-listener \
  --ro-sensors-dir /tmp/m15-r3/ro/sensors \
  --volatile-dir /tmp/m15-r3/volatile
```
预期：返回 `0`，确认 `sns_reg_config`、JSON 配置数量及关键 `sky_*` 匹配条件全部校验通过，且不触碰 `/dev/fastrpc-adsp`。

### 7.3 真机受控运行（单进程、有界时长，例如 25 秒）
```sh
# 记录运行前 dmesg 基准与 persist 挂载状态（确认未挂载 persist）
mount | grep -i persist || echo "NO_PERSIST_MOUNT"
dmesg | tail -n 30 > /tmp/m15-r3/dmesg-before.txt

# 启动受控 listener（前台或记录 PID，25 秒后自动优雅退出）
/tmp/m15-r3/m15-ssc-listener \
  --run-live \
  --device /dev/fastrpc-adsp \
  --ro-sensors-dir /tmp/m15-r3/ro/sensors \
  --volatile-dir /tmp/m15-r3/volatile \
  --duration-s 25 \
  > /tmp/m15-r3/listener.log 2>&1 &
LPID=$!

# 等待 5 秒让 Registry 初始化完成，再执行原版 T1 探针检查 SUID
sleep 5
/tmp/m15-r2/probe --lookup timer         > /tmp/m15-r3/probe-timer.txt 2>&1
/tmp/m15-r2/probe --lookup registry      > /tmp/m15-r3/probe-registry.txt 2>&1
/tmp/m15-r2/probe --lookup accel         > /tmp/m15-r3/probe-accel.txt 2>&1
/tmp/m15-r2/probe --lookup mag           > /tmp/m15-r3/probe-mag.txt 2>&1
/tmp/m15-r2/probe --lookup ambient_light > /tmp/m15-r3/probe-als.txt 2>&1

# 等待 listener 自然退出（或必要时 kill -TERM $LPID）
wait $LPID
echo "listener_rc=$?"

# 核对易失输出与内核日志（绝不打印文件内容，仅列出文件名与大小）
ls -la /tmp/m15-r3/volatile /tmp/m15-r3/volatile/registry 2>&1
dmesg | tail -n 80 > /tmp/m15-r3/dmesg-after.txt
```

### 7.4 清理与回退
```sh
# 仅在确认进程退出和日志归档后，核对本次暂存文件清单并逐项删除。
```

---

## 8. 止损与回退条件

一旦真机验证出现以下任一情况，**立即停止测试、发送 `SIGTERM` 退出 listener 并回退清理 `/tmp/m15-r3`，不得重试循环**：
1. `dmesg` 出现任何新增 SMMU / IOMMU fault、内核 Oops / BUG / WARN 或 ADSP / remoteproc 远端重启（SSR）；
2. `m15-ssc-listener` 无法在收到 `SIGTERM` 后 `15 s` 内退出（卡死在不可中断 `D` 态超过 `close()` 的 10 秒内核超时）；
3. 日志中出现意料之外的写入尝试或路径逃逸告警且数量异常飙升；
4. `FASTRPC_IOCTL_INIT_ATTACH_SNS` 或 `adsp_listener_init2` 返回内核错误（先保存 `listener.log` 与 `dmesg`，停止继续探测）。
