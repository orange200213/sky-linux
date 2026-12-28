# M15-T1-R2：FastRPC Stage 2 传感器 PD 附着审计与最小探针设计

> 状态：离线审计与探针设计已完成（基线 `#93` + Stage 1 临时 DT + `fastrpc.ko`，仓库提交 `8352363`）。本轮未操作设备，未修改内核缓存树、正式 DTS、打包脚本、rootfs 或 M14，未分发厂商文件。
>
> **范围边界**：本阶段**仅**验证从主线 FastRPC 接口附着 ADSP `sensors_pd` 是否成功且安全，**不运行 listener、不提供文件、不写 persist、不进入 T2**。附着完成后复测 `timer`/`registry`/`accel` 时，空列表不否定附着成功（因尚无 `apps_std` 文件服务）。

---

## 1. 审计结论与附着安全判定

| 审计问题 | 离线结论 | 证据来源 |
|---|---|---|
| Android `createstaticpd:sensorspd` 实际执行了什么内核操作？ | **不是** `CREATE_STATIC`！`'":;./\createstaticpd:sensorspd` 仅是 `libadsprpc.so` 用户态控制 URI，内部把 `"sensorspd"` 映射为 `attach_mode = 2`，随后在 `apps_dev_init()` 中调用下游 `FASTRPC_IOCTL_INIT (0xc0285206)` 且 **`flags = 3`（`FASTRPC_INIT_ATTACH_SENSORS`）**，不传文件名、不分配 2 MiB 远端堆。主线等价接口为 **`FASTRPC_IOCTL_INIT_ATTACH_SNS`（`_IO('R', 8)` = `0x00005208`）**。 | `out/tmp/m15-t1-r1/libadsprpc.so` 反汇编（`0x3de5c..0x3dea0`, `0x32480`, `0x32c3c..0x32c5c`, `0x380e`, `0x330d8..0x3311c`）+ `sscrpcd-init.txt` / `sscrpcd-log.txt` |
| 主线 `INIT_ATTACH_SNS` 是否与 SM4450 固件匹配？ | **匹配**。`adsp.b20`（`sensors_pd`）使用 `fastrpc_sprocess.c` / `fastrpc_kprocess_createk` / `fastrpc_kprocess_destroyk`，与 `FASTRPC_RMID_INIT_ATTACH (0)` + `pd = SENSORS_PD (2)` 一致；而 `adsp.b29`（`audio_pd`）才是 `fastrpc_dsp_process_static_pd.c` / `fastrpc_uprocess.c`（对应 `audiopd` 的 `flags = 2` `FASTRPC_INIT_CREATE_STATIC`）。 | `out/tmp/m15-t1/adsp/adsp.b20`、`adsp.b29`、`drivers/misc/fastrpc.c` L128, L1270, L1842-1856, L2321-2322 |
| 主线 `open()`/`close()`（`--open-only`）是否零通信？ | **否！重要发现**：主线 `fastrpc_device_release()`（L1737-1755）**无条件**调用 `fastrpc_release_current_dsp_process(fl)` 并**丢弃返回值**。因此 `--open-only` 在 `close()` 时就会向 `ROOT_PD (0)` 发送一次真实 `FASTRPC_RMID_INIT_RELEASE (1)` RPC 并触发首次 `compute-cb@3` DMA 映射（IOVA `0xfffff000` → `0x3fffff000`）与最长 10 秒不可中断等待！ | `drivers/misc/fastrpc.c` L1721-1755, L1320-1333 |
| 原厂 IOVA 窗口与主线差异是否阻止安全附着？ | **不阻止受控验证，但存在需门控的残余风险**：原厂 DT 设 `qcom,iommu-dma-addr-pool = <0x80000000 0x78000000>`（上限 `0xf7ffffff`），主线 `iova.c` 自顶向下首次分配 `0xfffff000`（加 SID 3 后为 `0x3fffff000`），与 SM6350/SM8450/SM8550/Kodiak/Hamoa 主线一致。因 `--open-only` 的 `close()` 已率先走通 `0x3fffff000` 首次映射，先做 `--open-only` 门控（核对 `close` 耗时、无 SMMU fault、无 ADSP 重启）再做单次 `--attach-sns` 可将风险隔离到最低。 | `out/tmp/android-live.dts` L7773/7782/7791；`drivers/iommu/dma-iommu.c` L760-804；`drivers/iommu/iova.c` L246-247 |
| 综合安全判定 | **允许交付 `--open-only` + 单次 `--attach-sns` 最小探针**，须严格按“基线确认 → `--open-only` 门控 → 健康复核 → 仅当无异常才执行单次 `--attach-sns`”顺序推进；禁止自动重试、禁止回退其他 ioctl、禁止运行 `CREATE_STATIC`。 | 见 §2～§5 |

---

## 2. Android `sscrpcd` 全链路逆向追踪（字符串 → 用户态分支 → 下游 ABI → 主线 ioctl）

核对材料（均位于 `out/tmp/m15-t1-r1/`，仅离线只读分析）：
- `sscrpcd-init.txt`（255 行）、`sscrpcd-log.txt`（565 行）
- `sscrpcd`（15,072 字节）、`libadsp_default_listener.so`（15,056 字节）、`libssc_default_listener.so`（15,056 字节）、`libadsprpc.so`（409,360 字节）

### 2.1 四层调用链（精确地址与偏移）

1. **进程入口：`sscrpcd`**（`sscrpcd.rc` 启动命令：`/vendor/bin/sscrpcd sensorspd`）
   - 检查 `stat("/sys/kernel/boot_slpi")`（字符串偏移 `0x071f`）：
     - 若存在独立 SLPI：加载 `libssc_default_listener.so`（`DT_NEEDED: libsdsprpc.so`，默认 domain 2 = SDSP）。
     - 若不存在（SM4450 传感器位于 ADSP 内，无独立 SLPI）：加载 **`libadsp_default_listener.so`**（`DT_NEEDED: libadsprpc.so`，默认 **domain 0 = ADSP**）。
   - 解析 `adsp_default_listener_start`（`0x06ef`）并循环调用，失败时 `usleep` 重试。`sscrpcd-init.txt` L3 与 `sscrpcd-log.txt` L3 均显示 `on domain 0`，实证运行的是 `libadsp_default_listener.so` + `libadsprpc.so`。

2. **监听封装库：`libadsp_default_listener.so`**（与 `libssc_default_listener.so` 代码完全同源，仅链接库不同）
   - `adsp_default_listener_start(argc, argv)`（`.text` `0x103c..0x1204`，`adsp_default_listener.c:58..91`）：
     - `0x1068`: `cmp w0, #0x2`（检测 `argc >= 2`）；因传入了 `argv[1] = "sensorspd"`，将前缀 `'":;./\createstaticpd:`（`.rodata` `0x08f2`，22 字节）与 `argv[1]` 拼接得到 **`'":;./\createstaticpd:sensorspd`**（无参时才用 `0x0c1b` 的 `'":;./\attachguestos`）。
     - `0x11bc`: 打印 `adsp_default_listener.c:67:adsp_default_listener_start started`。
     - `0x11d4`: `setenv("ADSP_LISTENER_MEM_CACHE_SIZE", "1048576", 0)`。
     - `0x1200`: 调用 `remote_handle_open("'\":;./\\createstaticpd:sensorspd", &fd)`。
     - 随后调用 `remote_handle_open("adsp_default_listener", &listener_fd)` → `adsp_default_listener_register()` → `remote_handle_open("'\":;./\\geteventfd", &pfd.fd)` → `poll(&pfd, 1, -1)`。

3. **用户态路由分支：`libadsprpc.so` `remote_handle_open_domain()`**（`.text` `0x3d93c..0x3dea0`，`fastrpc_apps_user.c:1413..1460`）
   - 匹配前缀 `'":;./\createstaticpd`（`0x3d944` → `0xf7d8`），打印 `"creating static pd on domain: %d"` 后调用 `fastrpc_init_once()`，**此处不打开设备也不发任何 ioctl**，仅按冒号后的 PD 名写入 `domain_ctx[domain]` 偏移 **`+96` (`+0x60`)** 的用户态附着模式枚举：

   | URI 后缀 | 比较指令位置与字符串地址 | 写入 `domain_ctx[0]+0x60` 的值 | 返回给调用者的 handle |
   |---|---|---|---|
   | `"audiopd"` | `0x3ddf4`（`0x1e996`） | **`1`**（`0x3de28..0x3de2c`） | `0xffffffff`（直接返回 0） |
   | **`"sensorspd"`** | **`0x3de64`（`0x1d71d`）** | **`2`**（`0x3de98..0x3de9c`） | **`0xffffffff`（直接返回 0）** |
   | `"rootpd"` | `0x3deac`（`0x0bee0`） | **`3`**（`0x3dee0..0x3dee4`） | `0xffffffff`（直接返回 0） |

   - **这就完整解释了 `sscrpcd-init.txt` 与 `sscrpcd-log.txt` 的重试日志**：每次重试中 `remote_handle_open("'\":;./\\createstaticpd:sensorspd")` 立即打印 `Successfully opened handle 0xffffffff ... on domain 0`（因为它只在用户态写内存标记 `attach_mode = 2`）；真正触发内核打开设备和附着的是紧随其后的 `remote_handle_open("adsp_default_listener")`！开机早期 ADSP 尚未就绪时后者连续返回 `Error 0x200`，待 `18:19:52.281` ADSP 就绪后附着成功，线程 `1486` 随即通过 `apps_std_imp.c:874` 打开 `/vendor/etc/sensors/sns_reg_config`、`/vendor/etc/sensors/config/*.json` 及 `/mnt/vendor/persist/sensors/registry/registry/*`。

4. **下游内核 ABI 分发：`libadsprpc.so` `apps_dev_init()`**（`.text` `0x32480..0x33184`，`fastrpc_apps_user.c:3111..3165`）
   - `0x32480`: `ldr w24, [x8, #96]` 读取上一步保存的 `attach_mode`；打开 `/dev/adsprpc-smd-secure`；对 `w24 ∈ {2, 3}` 可选调用下游 `FASTRPC_IOCTL_CONTROL (0xc00c520c)`（非致命）与 `FASTRPC_IOCTL_GETINFO (0xc0045208)`。
   - `0x32c3c..0x32c5c`: 以 `w8 = w24 + 1` 查询位于 `.rodata` **`0x380e`** 的 5 项跳转表（基址 `0x32c60`，`target = 0x32c60 + (u16 << 2)`）：

   | `w24` (`attach_mode`) | 跳转目标 | 日志与用户态分支 | 下游 Android ioctl (`0xc0285206` = `FASTRPC_IOCTL_INIT`, 40B) | 对应主线 `include/uapi/misc/fastrpc.h` ioctl |
   |---|---|---|---|---|
   | `-1`（默认动态用户 PD） | `0x32d38` | 加载 `fastrpc_shell_*` | `flags = 1` (`FASTRPC_INIT_CREATE`) | `FASTRPC_IOCTL_INIT_CREATE` (`_IOWR('R', 5, ...)`) |
   | `0` (`attachguestos`) / `3` (`rootpd`) | `0x32c60` | `"%s: attaching to guest OS for domain %d"` | `flags = 0` (`FASTRPC_INIT_ATTACH`) | `FASTRPC_IOCTL_INIT_ATTACH` (`_IO('R', 4)`) |
   | `1` (`audiopd`) | `0x32f84` → `0x330b4` | 传 `"audiopd"` 与 `0x200000` (2 MiB) 堆大小 | `flags = 2` (`FASTRPC_INIT_CREATE_STATIC`, `memlen=0x200000`, `filelen=8`) | `FASTRPC_IOCTL_INIT_CREATE_STATIC` (`_IOWR('R', 9, ...)`) |
   | **`2` (`sensorspd`)** | **`0x330d8` → `0x3311c`** | **`"%s: attaching to sensors PD for domain %d"`（`fastrpc_apps_user.c:3162`）** | **`flags = 3`（`FASTRPC_INIT_ATTACH_SENSORS`），无 `file`、无 `memlen`、无远端堆** | **`FASTRPC_IOCTL_INIT_ATTACH_SNS`（`_IO('R', 8)` = `0x00005208`）** |

### 2.2 证据、缺口与反证表

| 项 | 事实 / 推断 | 缺口与反证方法 |
|---|---|---|
| `createstaticpd:sensorspd` 走 `ATTACH_SENSORS` 而非 `CREATE_STATIC` | **机器码实证**：`0x3de9c` 存 `2` → `0x380e[3]` 跳 `0x330d8` → `w8 = 3` → `ioctl(0xc0285206)`。 | 反证：若实机单次 `FASTRPC_IOCTL_INIT_ATTACH_SNS` 返回明确 DSP 错误码（如 `0x200` / `-EINVAL` / `-ENOENT`），说明 SM4450 ADSP `fastrpc_sprocess` 对主线 `msg` 格式或 `client_id` 有额外差异，须记录原始返回值停止分析，**不自动切换其他 ioctl**。 |
| 下游 `FASTRPC_IOCTL_CONTROL (0xc00c520c)` 与 `FASTRPC_IOCTL_GETINFO (0xc0045208)` 在主线是否必需？ | **推断：非必需**。`libadsprpc.so` 在 `0x324fc` 对 `CONTROL` 失败仅打日志继续执行；主线 `drivers/misc/fastrpc.c` 不依赖这两个下游 ioctl 即可发 `INIT_ATTACH_SNS`。 | 反证：若 `INIT_ATTACH_SNS` 失败，需对比主线 `fastrpc_msg` 与下游 `fastrpc_msg` 结构体字段布局及 `FASTRPC_IOCTL_GET_DSP_INFO` 能力位。 |
| `sscrpcd-log.txt` 中 `apps_dev_init` 信息级日志未出现 | 属实（Android 默认 logcat 级别未输出 `0x12` DEBUG 级 `apps_dev_init`）；因此本审计通过直接反汇编 `libadsprpc.so` 补足了静态确定性证据，而非依赖猜测。 | 已由二进制反汇编补齐，无日志级歧义。 |

---

## 3. 主线 `drivers/misc/fastrpc.c` 深度审计（`#93` 源码树）

核对基线：`/root/sky-build/linux-7.3-2d2255712702/drivers/misc/fastrpc.c`（2817 行）与 `include/uapi/misc/fastrpc.h`（172 行）。

### 3.1 `open()` → `FASTRPC_IOCTL_INIT_ATTACH_SNS` → `close()` 精确执行路径

1. **`open("/dev/fastrpc-adsp", O_RDWR | O_CLOEXEC)`**（`fastrpc_device_open` L1757-1799）：
   - 分配清零的 `struct fastrpc_user *fl`：**`fl->pd = 0`（`ROOT_PD`）**。
   - `fastrpc_session_alloc(fl)`（L1688-1709）：从未占用的 session 表中分配第一个有效槽位——在当前 DT（`compute-cb@3/4/5` 共 6 个 session）下，首个打开者获得 **`compute-cb@3`（`sid = 3`，IOMMU 组 12）**，并设置 **`fl->client_id = 1`**。
   - **重要**：`open()` 本身不分配 DMA 缓冲、不向 ADSP 发送任何 GLINK 消息。

2. **`ioctl(fd, FASTRPC_IOCTL_INIT_ATTACH_SNS)`**（L2321-2322 → `fastrpc_init_attach(fl, SENSORS_PD)` L1842-1856）：
   - `FASTRPC_IOCTL_INIT_ATTACH_SNS` = `_IO('R', 8)` = `0x00005208`（无用户态指针参数）。
   - 设置 **`fl->pd = SENSORS_PD (2)`**（L1852）。
   - 构造内核内参：`args[0] = { .ptr = &client_id (1), .length = 4, .fd = -1 }`，`sc = FASTRPC_SCALARS(FASTRPC_RMID_INIT_ATTACH /* 0 */, 1, 0) = 0x00010000`。
   - 调用 `fastrpc_internal_invoke(fl, /* kernel = */ true, FASTRPC_INIT_HANDLE /* 1 */, sc, args)`：
     - **内存映射**：`fastrpc_get_args()`（L1080-1192）因 `fl->sctx->sid == 3 != 0` 调用 `fastrpc_buf_alloc(fl, cb3_dev, pkt_size, &ctx->buf)`（`pkt_size` < 4 KiB，按页映射，**不使用 `adsp-heap` 保留内存，也不调用 `qcom_scm_assign_mem()`**）。
     - **GLINK 报文**：`fastrpc_invoke_send()`（L1254-1284）填写：
       - `msg->client_id = 0`（因 `kernel == true`，L1268）
       - `msg->tid = current->pid`
       - `msg->ctx = ctx->ctxid | SENSORS_PD(2)`（低 8 位承载 `pd = 2`，bits 15:8 为 `idr` 槽位，bits 63:16 为单调递增序列号）
       - `msg->handle = 1`（`FASTRPC_INIT_HANDLE`）
       - `msg->sc = 0x00010000`
       - `msg->addr = ctx->buf->dma_addr`（`iova + (3ULL << 32)`）
       - `msg->size = PAGE_SIZE`（4096）
     - **返回值语义（关键）**：L1405 `err = ctx->retval;` —— 若内核传输成功但 DSP 返回了非零错误码（例如正的 AEE 错误码 `0x200` = `512`），`ioctl()` 在用户态**可能返回正数而非 `-1`**！因此探针必须检查 `raw_rc != 0`，将 `raw_rc > 0` 明确识别为异常正返回错误，而不能只判断 `raw_rc < 0`。

3. **`close(fd)` 清理与隐藏的 `--open-only` 行为**（`fastrpc_device_release` L1737-1755）：
   - **无条件发包**：无论此前是否调用过任何 ioctl，`fastrpc_device_release()` L1743 都会调用 `fastrpc_release_current_dsp_process(fl)`，向 `FASTRPC_INIT_HANDLE (1)` 发送 `FASTRPC_RMID_INIT_RELEASE (1)`（`sc = 0x01010000`），携带当前 **`fl->pd`** 与 `args[0] = fl->client_id (1)`：
     - **`--open-only` 路径**：`fl->pd == ROOT_PD (0)` → `close()` 向 **ADSP Root PD** 发 `INIT_RELEASE`，并执行首次 `compute-cb@3` `dma_alloc_coherent()` 映射！
     - **`--attach-sns` 路径**：`fl->pd == SENSORS_PD (2)` → `close()` 向 **ADSP Sensors PD** 发 `INIT_RELEASE`（对应 `adsp.b20:0x15d594` `fastrpc_kprocess_destroyk` / `fastrpc_group_destroy pidA: 1`），通知 DSP 释放本次附着会话。
   - **静默吞错**：`fastrpc_device_release()` **丢弃** `fastrpc_release_current_dsp_process(fl)` 的返回值并恒返回 `0`（L1754）！如果 `INIT_RELEASE` 在内核超时 10 秒返回 `-ETIMEDOUT`，用户态 `close(fd)` 仍然返回 `0`！
   - **对策**：探针必须用 `CLOCK_MONOTONIC` 精确测量 `close()` 耗时；若 `close_ms >= 9000` ms，立即判为疑似静默超时并输出告警与非零退出码（`8`），阻止进入下一步。
   - 随后释放 `fl->sctx`（`session->used = false`）并 `fastrpc_user_put(fl)`。

### 3.2 阻塞调用与超时边界（不可中断 `D` 状态）

查看 `drivers/misc/fastrpc.c` L1320-1333：
```c
if (kernel) {
    if (!wait_for_completion_timeout(&ctx->work, 10 * HZ))
        err = -ETIMEDOUT;
} else {
    err = wait_for_completion_interruptible(&ctx->work);
}
```
- **核心事实**：`FASTRPC_IOCTL_INIT_ATTACH_SNS` 与 `close()` 内部的 `fastrpc_release_current_dsp_process()` 均传入 **`kernel = true`**，因此两者都会进入 **`TASK_UNINTERRUPTIBLE`（`D` 状态）**，内核硬超时为 **`10 * HZ` = 10 秒**：
  1. **用户态 `timeout` / `SIGINT` / `SIGTERM` / `SIGKILL` / `alarm()` 均无法打断 `D` 状态**；信号只会在 10 秒内核超时返回 `-ETIMEDOUT` 后才生效。
  2. 单次 `--open-only` 最坏阻塞：**~10 秒**（仅 `close()` 的 `INIT_RELEASE`）。
  3. 单次 `--attach-sns` 最坏阻塞：**~20 秒**（`ioctl` 10 秒 `-ETIMEDOUT` + `close()` 10 秒 `-ETIMEDOUT`；若加 `--hold-ms`，仅在 `ioctl == 0` 时生效且上限 5000 ms）。
  4. **超时后资源滞留与禁止重试原因**：`fastrpc_internal_invoke()` L1410-1416 在 `err == -ETIMEDOUT` 时特意不释放 `ctx`（防止晚到的 GLINK 回调 UAF）；若 DSP 永不回复，`fastrpc_invoke_send()` L1275 持有的 `ctx` 引用将持续占用 1 个 `idr` 槽与 `fl`/`cctx` 引用。因此**出现超时必须立即停止，绝不重试，绝不并发制造多个挂起进程**；且 `#93` 未开启模块卸载，**禁止 `rmmod`**，需回退时直接整机重启。

### 3.3 原厂 IOVA 窗口与主线差异对首次调用的影响

| 维度 | 原厂 Android DT (`out/tmp/android-live.dts` L7773/7782/7791) | 主线 Linux (`drivers/misc/fastrpc.c` + `drivers/iommu/dma-iommu.c` + `iova.c`) |
|---|---|---|
| IOVA 池定义 | `qcom,iommu-dma-addr-pool = <0x80000000 0x78000000>` → 有效范围 **`0x80000000 .. 0xf7ffffff`** | 忽略下游专有属性；`fastrpc_cb_probe` L2413 设 `dma_set_mask(dev, DMA_BIT_MASK(32))` → 有效范围 **`0x00001000 .. 0xfffff000`** |
| 首次分配地址 | 下游 IOVA 分配器落入 `0x80000000..0xf7ffffff` | `alloc_iova()`（`drivers/iommu/iova.c` L246-247）**自顶向下**分配，首个 4 KiB 页为 **`IOVA = 0xfffff000`** |
| 叠加 SID 后送给 DSP 的 `msg->addr` | `0x3_8000_0000 .. 0x3_f7ff_f000` | `0xfffff000 + (3ULL << 32)` = **`0x3fffff000`**（高于原厂上限 `0xf8000000`！） |
| 主线同类 SoC 先例 | SM6350 / SM8450 / SM8550 / Kodiak / Hamoa 均未在主线 DTS 限制 `compute-cb` IOVA 池 | `arm-smmu` stage-1 为 `SID 0x1003` 建立完整 32-bit 页表映射；`adsp.b08`/`adsp.b20` 未见硬编码 `0xf8000000` 检查 |

**工程影响与门控策略**：
1. 因为 `--open-only` 的 `close()` 就会对 `compute-cb@3` 发起首次 `dma_alloc_coherent()` 并把 `0x3fffff000` 交给 ADSP（`ROOT_PD` `INIT_RELEASE`），**`--open-only` 本身就是 IOVA `0xfffff000` 安全性的第一道实战闸门**：
   - 若 `--open-only` 在毫秒级完成 `open` + `close`、且独立 SSH 的 `dmesg` 无 `arm-smmu` fault、无 `fastrpc` 错误、无 ADSP 异常 → 证明 SM4450 `apps_smmu` + ADSP 可正常翻译和映射主线自顶向下分配的 `0x3fffff000`，此时方可继续执行单次 `--attach-sns`！
   - 若 `--open-only` 的 `close()` 耗时逼近 10 秒或触发 `arm-smmu` fault / ADSP 异常 → **立即停止，严禁执行 `--attach-sns`**！后续需分析是否要给 `compute-cb` 增加主线标准 `reserved-memory` / IOVA 保留机制或排查 SMMU/TBU 配置。

---

## 4. 最小探针设计（`tools/m15-fastrpc-attach.c`）

### 4.1 设计约束

- **默认安全**：无参运行报错并打印用法（退出码 `2`）；`-h`/`--help` 打印用法并退出（`0`），**绝不打开设备**。
- **固定路径**：生产二进制硬编码 `/dev/fastrpc-adsp`（不提供自定义路径开关），打开后用 `fstat()` 核实 `S_ISCHR` 并输出 `major:minor`。
- **两个互斥显式模式**：
  - `--open-only`：`open` → `fstat` → 可选 `--hold-ms N`（`0..5000` ms，默认 `0`）→ `close`。
  - `--attach-sns`：`open` → `fstat` → **仅一次** `ioctl(fd, FASTRPC_IOCTL_INIT_ATTACH_SNS)`（`0x00005208`）→ 若成功可选 `--hold-ms N`（`0..5000` ms）→ `close`。
- **绝对禁止项**：禁止重试、禁止回退任何其他 ioctl、禁止 `ROOT_PD` 附着、禁止 `CREATE_STATIC`、禁止共享堆/DMA-BUF 分配、禁止手动 SCM 调用、禁止常驻服务。
- **UAPI 一致性**：编译时直接包含 `#93` 内核缓存树导出的 UAPI 头文件 `/root/sky-build/linux-7.3-2d2255712702/include/uapi/misc/fastrpc.h`，并在编译期用 `_Static_assert(FASTRPC_IOCTL_INIT_ATTACH_SNS == _IO('R', 8), ...)` 锁死 ioctl 号。

### 4.2 退出码约定

| 退出码 | 宏名 | 含义 |
|---|---|---|
| `0` | `EXIT_OK` | 帮助信息或所选模式（`open`/`stat`/可选 `ioctl`/可选 `hold`/`close`）全部干净完成且无超时嫌疑 |
| `2` | `EXIT_USAGE` | 缺少模式、模式冲突、未知参数或 `--hold-ms` 越界（不在 `0..5000`） |
| `3` | `EXIT_OPEN_FAIL` | `open("/dev/fastrpc-adsp")` 失败 |
| `4` | `EXIT_NOT_CHARDEV` | `fstat()` 失败或目标非字符设备（不调用 ioctl，直接关闭） |
| `5` | `EXIT_IOCTL_FAIL` | `ioctl` 返回 `< 0` 且 `errno != ETIMEDOUT` |
| `6` | `EXIT_IOCTL_TIMEOUT` | `ioctl` 返回 `< 0` 且 `errno == ETIMEDOUT`（内核 10s 超时） |
| `7` | `EXIT_IOCTL_POS_RET` | `ioctl` 返回异常正值（`raw_rc > 0`，如 DSP AEE 错误码） |
| `8` | `EXIT_CLOSE_FAIL` | `close()` 返回 `< 0` 或 `close()` 耗时 `>= 9000 ms`（疑似静默 `INIT_RELEASE` 10s 超时） |
| `9` | `EXIT_INTERRUPTED` | `--hold-ms` 等待被信号中断（仍执行干净 `close()`） |

---

## 5. Operator 实机执行建议顺序与停止条件

> 所有操作仅在已通过 Stage 1 的临时 DT + 已加载 `fastrpc.ko` 环境中进行；严禁把测试二进制或模块写入 rootfs 持久化目录（全部放 `/tmp`）。

1. **前置基线与独立日志留存**：
   - 在独立 SSH 会话持续采集内核日志：`dmesg -wT | tee /tmp/m15-r2-dmesg.log`。
   - 复核 `/dev/fastrpc-adsp`（`crw------- root root`）、`remoteproc0`（`adsp` `running`）、`remoteproc1`（`wpss` `running`）、`fastrpc` 模块已加载、音频/Wi-Fi 正常，并用原探针 `/tmp/m15-ssc-probe timer` 确认 `count=1`。
2. **第一步（对照与 IOVA 门控）：`--open-only`**：
   ```bash
   sudo /tmp/m15-fastrpc-attach --open-only
   ```
   - 核对退出码 `0`、`is_chr=1`、`close` 耗时远小于 `9000 ms`（预期数毫秒），且独立 SSH 的 `dmesg` 无 `arm-smmu` fault、无 `fastrpc` 错误、无 ADSP 重启。
   - **任一异常立即停止，绝不执行 `--attach-sns`**。
3. **第二步（单次附着）：`--attach-sns`**（可选 `--hold-ms 2000` 供另一终端并行观测，不设常驻）：
   ```bash
   sudo /tmp/m15-fastrpc-attach --attach-sns
   # 如需短暂并行检查 fd/进程状态，可单次使用（上限 5000 ms）：
   # sudo /tmp/m15-fastrpc-attach --attach-sns --hold-ms 2000
   ```
   - **注意超时边界**：若无响应最多等待内核 10s（`ioctl`）+ 10s（`close`）≈ 20s；不可用 `timeout` 强杀 `D` 状态进程，也**禁止重试**。
4. **第三步（附着后健康与原探针复测）**：
   - 检查 `dmesg` 无 SMMU fault、无 ADSP/WPSS crash 或 SSR、无 `No context ID matches response`；
   - 复查 `aplay -l`、静音播放、`wlan0`、电池状态；
   - 用原探针复测 `timer`、`registry`、`accel`（`timer` 必须仍为 `1`；`registry`/`accel` 为空不否定 Stage 2 附着成功）。
5. **异常与回退**：
   - 出现任何错误返回、异常正值、10s 超时嫌疑、SMMU fault、远端重启或音频/网络回归 → **立即停止，不重试，不 `rmmod`**；
   - 如发生重启/崩溃，第一时间按操作手册保全 `/sys/fs/pstore/*`；
   - 需要回到干净基线时直接 `sudo reboot`（恢复闪存中的 `#93` 原版 boot 镜像）。
