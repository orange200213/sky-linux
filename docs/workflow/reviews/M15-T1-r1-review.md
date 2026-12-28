# M15-T1-R1 · FastRPC Stage 1 实机验收

2026-12-28 · dfe3fa0 · [设计](../../m15-sensors/T1-R1-DESIGN.md) · [下一轮](../briefs/M15-T1-r2-attach.md)

**Stage 1 绑定通过，T1 仍未取得 accel。** 设备留在临时 DT + 已加载模块状态。未打开 FastRPC 节点，未附着 PD，未运行 listener。正式 DTS、内核、rootfs 镜像和分区未改。

## 复核与 Android 证据

- 检查脚本自测 5/5，实参 soc_id=568 时 60 项中 38 匹配，22 不匹配。原厂 DT 核对 12 MiB 池、VMID 0x16/0x25、SID 0x1003–0x1005 与 shared-cb=4。主线 non-secure-domain 是移植选择，不能由 Android 节点名推导访问权限。
- Android soc0 实测 hw_platform=QRD、platform_subtype=QRD、platform_subtype_id=0、platform_version=65536、soc_id=568、revision=1.0。boardid=S88029JA1（有 NUL 填充）。启动完成后两个 persist.vendor.sensors.enable.property 和 property1 均未设置。registry 仅列文件名，187 项。
- sscrpcd PID 919 启动曾重试，随后日志有 createstaticpd:sensorspd on domain 0，并由 apps_std_imp.c 成功打开 /vendor/etc/sensors/sns_reg_config、/vendor/etc/sensors/config/sky_bma4xy_first_0.json 与 /mnt/vendor/persist/sensors/registry/registry/bma4_0_platform.config。证明 Android 侧实际文件访问；上层名称仍不能证明 Linux 应调用哪个 ioctl。

## Linux 对照

原 DTB 与隔离基线逐字节相同。原 Image、原 shim 打包流程，复打包基线仅末页 cpio 元数据不同。复用原末页并确认候选内嵌相同 Image 和目标 DTB。adb reboot bootloader 后仅 fastboot boot 临时启动。

| 项 | 结果 |
|---|---|
| boot-test.img SHA-256 | 15d27542d963c2121fd0a08ff8c9b24cd43326be070e34b8f6c323d780e43208 |
| fastrpc.ko SHA-256 | 513cbf48d069991b1c6f679477c074ac644508ec53b22ac58df02d4a8d7c5756 |
| 加载前 | RPMsg 有 of_node，label adsp，adsp-heap 0xff000000–0xffbfffff，timer=1，accel=0 |
| 加载后 | insmod 返回 0，/dev/fastrpc-adsp root:root 0600，compute-cb@3/4/5 均绑定，IOMMU 组 12/13/14 |
| 两轮查询 | timer 四次非空，accel 六次为空，registry、mag、ambient_light 为空。未见 SMMU fault、ADSP 崩溃或重启 |
| 健康 | systemd、ADSP、WPSS running，Wi-Fi SSH、ALSA 枚举、两次静音播放正常。98% 且前后均 Not charging，未实证充电电流 |

本机 out/tmp/m15-t1-r1/ 含 before.txt、bind.txt、after.txt、stable.txt、sscrpcd-init.txt、sscrpcd-log.txt、soc.txt、registry-names.txt 和仅供本机离线核对的用户态库。backup/m15/t1-r1-stage1/ 保存两份启动镜像、模块、候选 DT 与差异、测试日志和 SHA256SUMS。

**回退**见设计 §5.5。#93 未启用模块卸载，/proc/modules 为 Live，lsmod 的 -2 不能当作实际引用数。重启后需重新 fastboot boot 对应镜像；重现实验还需重新推送和加载模块。
