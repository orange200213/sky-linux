# M15-T1-R3 · 隔离 listener 上机验收

2026-12-28 · 7a8bf6d 上的 Gemini R3 交付 · [设计](../../m15-sensors/T1-R3-DESIGN.md) · [后续 R4](../briefs/M15-T1-r4-registry-temp.md)

**部分通过。** 确认 ADSP 会经 apps_std 请求本机配置。尚未生成有效的 Registry 组，T1 未闭环。

## 环境与执行

- 保留 R2 的 Linux #93、R1 临时 DT、fastrpc.ko 和 /tmp/m15-r2/probe。核对模块及探针 SHA-256。重新编译 host、模拟测试和静态 AArch64，含真实配置的离线测试 5/5。设备端 listener SHA-256 为 eeece042efa4bbbeba896faf62f01630ae995616fa3862d501f560223de69e57。
- /tmp 为 tmpfs，/tmp/m15-r3 及 volatile 为新建 0700 目录。只暂存 sns_reg_config 和 60 个 JSON，逐文件验哈希，设为只读。干跑通过，7 项身份匹配，无输出文件。Android persist 未挂载。
- 只运行一次 --run-live --duration-s 25。独立 SSH 采集内核增量并在运行第 5.1–7.1 秒用 /tmp/m15-r2/probe --lookup <名称> --timeout-ms 3000 查询。看到重复拒绝后约第 19 秒主动 SIGTERM，未重试。自动监控仅匹配 DENY/escape 文本，漏掉数值 rc=39，须在下一版程序内按拒绝计数及时停机。

## 五项判定

| 项目 | 结果 | 证据 |
|---|---|---|
| 1 附着与注册 | 通过 | attach、init2、open、register 均 rc=0，分别 1.652、0.744、1.638、0.613 ms |
| 2 接收远端请求 | 通过 | 2300 次，remotectl 1，apps_std 2299，未知模块及 bad_requests 均为 0 |
| 3 读取配置 | 通过 | ro_cfg_opens=56，virt_id_opens=7，bytes_read=108780。打开次数不代表全部 JSON 已处理 |
| 4 生成 Registry | 未通过 | 仅 sns_reg_version 10 B，一次写入，零重命名，registry/ 下零文件。工具把任意写入判为 PASS，本轮不采信 |
| 5 获得 accel SUID | 未通过 | 运行中 3 次 accel 有效空响应，registry、mag、ambient_light 也为空。timer=1。退出后同样为空 |

## 首个可复现的阻塞点

最初 sns_reg_version 的 stat 返回 2，随后创建成功。48.690 ms 成功打开 sns_wrist_pedo.json，49.790 ms 首次看到以下失败（日志为规范化路径，未记录原始 mode）。

~~~text
op=apps_std_fopen_env path=/mnt/vendor/persist/sensors/registry/temp.json len=0 rc=39
~~~

共 1778 次沙箱拒绝，512 行日志额度内见 417 次上述失败，其余被限流的请求不能逐条归因。方法 19 进入 m15_vfs_fopen。m15_vfs_classify_path 在可写根仅允许 sns_reg_version 和 registry/ 子目录，open_into_slot 对 DENY 返回 M15_AEE_ENOSUCH=0x27。用未改动的 VFS 和模拟 wb 在主机空目录复现，直接 temp.json 和 registry/../temp.json 均为 39，sns_reg_version 和 registry/temp.json 均为 0。此处只证实拒绝原因，尚无成功重命名或硬件探测的证据。

## 退出和归档

stop_signal=15，工作线程被 EINTR 唤醒后 join 成功，关闭 listener 和 fd 均为 0，进程退出码 0。运行前后 dmesg 字节相同，历史显示故障仍为 5 条。ADSP、WPSS、systemd、Wi-Fi SSH 正常，静音播放返回 0，电池 98% Not charging，未测充电电流。

已清理本次手机暂存，保留 R2 环境。证据位于 out/tmp/m15-t1-r3/review/ 与 backup/m15/t1-r3-registry/，含 listener.log、parallel.txt、before、after、health.txt、replay.c 和 replay.txt。未归档 Registry 内容或校准值。
