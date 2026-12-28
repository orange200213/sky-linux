# M15-T1 · Linux #93 SSC 验收

2026-12-28，基线 3e68bd5。**接收探针，T1 部分通过。** [任务要求](../briefs/M15-T1-ssc-probe.md) 中非空 accel SUID 未达到，暂缓 T2。下一步为 [T1-R1](../briefs/M15-T1-r1-registry.md)。

## 复验

审查请求为动态发现后的一次 SUID lookup，register_updates=false。Operator 在 WSL 以 -O2 -Wall -Wextra -Werror 重编 host 和静态 ARM64，模拟测试 7/7，readelf AArch64、零 INTERP。重编和设备端 SHA-256 均为 578323a961ee727413233652932f03bb39103cc16dd4fe342f27491f11fa99bc。探针适用于本轮小列表，decode_suid_event 当前只保存前 64 项，勿用来证明完整枚举。

Android ADB → bootloader → fastboot boot 原 #93（SHA-256 34e49ac765b2ed56a516f93c1ac8146c251b6de3114654ebdfa97164f3be3738）。SSH 严格校验。只在 /tmp/m15-t1 放 probe 和 qrtrls。未刷写分区或加载模块。

| 查询 | 实测 |
|---|---|
| qrtrls 全表、0x190 过滤 | 均为 node 5 port 13，Android 为 port 18 |
| probe --list --timeout-ms 5000 | uptime 25.74、35.77、45.79 秒，均有结束标记、19 个端点、400 v1 inst 0 唯一，66 v1 inst 74 在 5:3 |
| probe --lookup accel --timeout-ms 8000 | 46.77 秒起连续三次 1–2 ms，QMI result/error 和 sns_result 全 0，匹配事件 count=0，退出 7。53、75、90、136 秒附近复查仍为空 |
| 非空对照 | suid、timer、async_com_port 各 1 项，timer 多次返回一致 |
| 其他空列表 | registry、sns_registry、interrupt、dae、ambient_light、mag、accel_cal、device_orient。仅说明对应名称本次未获 SUID |

~~~text
ENDPOINT service=0x190 raw_inst=0x00000001 ver=1 inst=0 node=5 port=13
QMI_RESP txn=1 qmi_result=0 qmi_error=0 client_id=0x0000000000000000 sns_result=0(SNS_STD_ERROR_NO_ERROR)
SUID_EVENT datatype=accel client_id=0x0000000000000000 ts=1165507938 count=0
SUID[0] high=0xd708b9787c3bb68a low=0x316563ee7e3ba813
PASS datatype=timer count=1 node=5 port=13 elapsed_ms=2
~~~

## 定位边界

运行中有 rpmsg:fastrpcglink-apps-dsp，但其 sysfs 下无 driver 和 of_node，/dev/fastrpc* 和 /lib/modules 均缺席。WSL 缓存有 fastrpc.ko。drivers/misc/fastrpc.c 的 fastrpc_rpmsg_probe 读取 DT label，缺失即返回错误；当前 UAPI 有 FASTRPC_IOCTL_INIT_ATTACH_SNS。仅复制模块不足以解决现状。

设备 adsp.b20 有 bma4xy、qmc630x、bu27030、sns_registry 和 /system/etc/sensors/sns_reg_config 字符串。Android 文件位于 /vendor/etc/sensors，输出指向 persist。尚未证明实际文件请求、路径转换、registry 外部可见性或硬件驱动启动状态。SSC 内部服务可用，优先查配置加载和 FastRPC 监听链，不能据空列表认定唯一原因。

结束时 systemd、ADSP、WPSS running，SSH 稳定，GStreamer 静音播放退出 0，无新增远端崩溃迹象。电池 98%，测试前后均 Not charging，未验证实际充电。原始记录在本机 out/tmp/m15-t1/ 的 base.txt、lists.txt、lookup.txt、matrix.txt、late.txt、final.txt、delayed.txt。
