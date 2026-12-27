# M12 GPU（Adreno 613 / SM4450）handoff

状态（2026-12-27 13:4x）：**内核侧 GPU 已打通**（`/sys/kernel/debug/dri/1/gpu` →
`gpu-initialized: 1`，`revision: 0 (06010300)`）；**Mesa 侧待升级**（trixie 自带 25.0.7 的
freedreno 不认 A613，glxinfo 仍是 llvmpipe；上游 Mesa 26.2.0 才加入 Adreno 613）。

## 参考（同一台机器、社区已有 mainline 成果）

* `cheipstudio-cmyk/cheip-os` 的 `devices/xiaomi-sky/STATUS.md` + `devices/xiaomi-sky/kernel/`
  （0013 加 a613 catalog、0015 GPU SMMU vote/limits、0016 显示、config-additions、它的 dts）。
* `manjuu08/firmware-xiaomi-sky`：GPU zap 固件 `qcom/sm4450/xiaomi/sky/a613_zap.mbn`
  （来自 stock OTA `OS2.0.210.0.VMWMIXM` 的 `vendor/firmware/gen6_3_26_0_zap.mbn`）；
  `a630_sqe.fw` 来自 linux-firmware（我们取自 gitlab kernel-firmware/linux-firmware qcom/a630_sqe.fw）。
* 上游 Mesa 26.2.0 relnotes："add Adreno 613 (Snapdragon 4 Gen 2) to device list"。
  Debian 仓库：26.1.6 只在 trixie-backports（无 613），**26.2+ 在 sid/forky**（如 26.3.2/26.3.3）；
  但 sid 包要求 libc6 >= 2.43 / libllvm22（trixie 是 2.41 / llvm19）→ 不用 sid 包，
  **在设备上从源码编译 freedreno 版 Mesa 26.3.3**（Debian pool `mesa_26.3.3.orig.tar.xz`）。

## 我们做了什么

### 1. 内核 7.3 树里本来已有的（无需补丁）
* `a6xx_catalog.c` 有 A613 条目：chip id 0x06010300、SQE `a630_sqe.fw`、zap `a613_zap.mbn`、
  `funcs = &a6xx_gmuwrapper_funcs`（GMU wrapper、无 GMU 固件）、`gbif_cx = a640_gbif`、
  speedbins `{0,0},{201,1},{213,2},{162,3}`。
* `adreno_is_a613()` 及 `a6xx_gpu.c` 的 A613 特判（GBIF_CX clear 等）。
* UBWC：`drivers/soc/qcom/ubwc_config.c` 有 `sm4450 → ubwc_2_0_hbb14`（UBWC 2.0、HBB14、
  7.3 的通用代码即得到 swizzle L2|L3、32-byte min access——与 cheip 的 sm4450_data 等价）。

### 2. 需要补的（已做）
* **`kernel/patches-build/extra/0015-clk-iommu-qcom-sm4450-gpu-power-on.patch`**（参照 cheip-os 0015）：
  - `gpucc-sm4450.c`：`gpu_cc_gx_gdsc` 加 `.parent = &gpu_cc_cx_gdsc.pd`（没有 GMU 来开 GX，内核要自己开）；
    probe 里 `qcom_branch_set_clk_en(regmap, 0x7000)`（`GPU_CC_HLOS1_VOTE_GPU_SMMU_CLK`，否则碰 GPU SMMU 就挂总线）；
  - `arm-smmu-qcom.c`：`qcom_adreno_smmu_500_cfg_probe()` 对 `qcom,sm4450-smmu-500` 限制
    `num_context_banks <= 5`、`num_mapping_groups <= 7`（原厂限制；实测 dmesg 已显示 5/7）。
* **DTS `dts/sm4450-xiaomi-sky.dts`**：
  - `gpu: gpu@3d00000` 的 `status` 由 `disabled` → `okay`（原来根本没 probe，`msm_dpu ... no GPU device was found`）；
  - **reserved-memory 修正**（关键！照 stock Android live DT `out/tmp/android-live.dts`）：
    `ipa_fw@89c00000`、`ipa_gsi@89c10000`、**`gpu_microcode@89c1a000`**（原来错写成
    0x89400000/0x89410000/0x8941a000，和 adsp 0x87300000+0x2900000 重叠）；
    地址错了 TZ 的 `PAS_MEM_SETUP` 会返回 -EINVAL：dmesg 看到
    `adreno 3d00000.gpu: error -22 setting up firmware qcom/sm4450/a613_zap.mbn`、`gpu hw init failed: -22`；
    改成 0x89c1a000 后消失。
* **固件**（放 `firmware/`，会被 build 脚本装到 `/lib/firmware/`）：
  - `firmware/qcom/a630_sqe.fw`（34188 B，sha256 1c21b527…；内核先找 `qcom/a630_sqe.fw`）；
  - `firmware/qcom/sm4450/a613_zap.mbn`（12088 B，sha256 4fdc1288…；对应 DT
    `zap-shader { firmware-name = "qcom/sm4450/a613_zap.mbn"; }`，region `gpu_microcode_mem`）。
  - `tools/build-sky-debian.sh` 的固件校验列表加了这两项；`firmware/SHA256SUMS` 更新。
* **`tools/build-sky-debian.sh`**：rootfs overlay 的 chmod 列表加 `sky-reboot-fastboot`
  （drvfs 上新建的脚本打包成 644，之前设备上要手动 chmod 755 才能跑）。

### 3. 上机验证（日志 `docs/gpu-handoff/logs/20261227-13*-gpu-probe*.txt`、`-gpu-status2.txt`）
* dmesg：`arm-smmu 3da0000.iommu: stream matching with 7 register groups / 5 context banks` ✓；
  `adreno 3d00000.gpu` probe、`msm_dpu ... bound 3d00000.gpu (ops a3xx_ops)` ✓；
  `[drm:adreno_request_fw] loaded qcom/a630_sqe.fw from new location` ✓；无 zap 报错 ✓；
  `devfreq 3d00000.gpu: Couldn't update frequency transition information.`（暂未深究，可能 OPP 表/告警，不影响 init）。
* `/sys/kernel/debug/dri/1/gpu`：`gpu-initialized: 1  revision: 0 (06010300)`、ringbuffer 正常。
* `/dev/dri/card1`、`renderD128` 存在；`msm` 的 drm device = card1。
* glxinfo：仍 `llvmpipe (LLVM 19.1.7) / 25.0.7 / Accelerated: no`（预期，Mesa 没升级）。

## 4. Mesa 26.3.3（freedreno）在设备上编译安装 —— 已完成 ✅（2026-12-27 14:0x）

* 设备上（WiFi 有外网）：3 GiB swapfile + zram；apt 装 build-essential、meson 1.7、ninja 1.12、gcc 14.2、
  glslang-tools、spirv-tools、python3-mako/yaml/jsonschema/ply、libdrm-dev、libx11(-xcb)-dev、xcb 各 -dev、
  libxshmfence-dev、libexpat1-dev、libzstd-dev、libelf-dev、libudev-dev、libglvnd-dev、libvulkan-dev、
  libgbm-dev、libxrandr/xrender/xdamage/xxf86vm/sensors-dev、zlib1g-dev、libpng-dev。
* 源：`http://deb.debian.org/debian/pool/main/m/mesa/mesa_26.3.3.orig.tar.xz`（91.8 MB）→ `/root/mesa-build/mesa-26.3.3`；
  确认 `src/freedreno/common/freedreno_devices.py` 有 `GPUId(613)`（26.2.0 起）。
* meson：`-Dbuildtype=release -Dprefix=/usr -Dlibdir=lib/aarch64-linux-gnu -Dplatforms=x11
  -Dgallium-drivers=freedreno -Dvulkan-drivers=freedreno -Dglx=dri -Degl=enabled -Dgles2=enabled
  -Dllvm=disabled -Dgbm=enabled -Dlibunwind=disabled -Dperfetto=false -Dtools=[] -Dfreedreno-kmds=msm`
  （1655 个 ninja 目标，`ninja -j4` 约 20 分钟）→ `ninja install` + `ldconfig`。
  安装产物：`/usr/lib/aarch64-linux-gnu/dri/msm_dri.so`（+kgsl）、`libgallium-26.3.3.so`、
  `libGLX_mesa.so.0.0.0`、`libEGL_mesa.so.0.0.0`、`libvulkan_freedreno.so`、
  `/usr/share/vulkan/icd.d/freedreno_icd.aarch64.json`。
  完整可复用脚本：`tools/m12-mesa-build-on-device.sh`。
* **必须 `systemctl restart lightdm`**：Xorg 起于开机时，进程里还是旧的 libGLX_mesa；重启后加载新 Mesa。
* 验收（日志 `docs/gpu-handoff/logs/20261227-14*-mesa2633-*.txt`）：
  - `glxinfo -B`（user sky, `DISPLAY=:0`）：`Vendor: freedreno (0x5143)`、**`Device: FD613`**、
    `Version: 26.3.3`、**`Accelerated: yes`**、OpenGL core 4.6 / compat 4.6 / GLES 3.2；
  - `glxgears -info`：`GL_RENDERER = FD613`、`GL_VERSION = 4.6 (Compatibility Profile) Mesa 26.3.3`、~89 FPS（vsync）；
  - `glmark2-es2`：`GL_RENDERER: FD613`、`GL_VERSION: OpenGL ES 3.2 Mesa 26.3.3`，各项 250–276 FPS；
  - `vulkaninfo --summary`：`deviceName = Turnip Adreno (TM) 613`、`driverName = turnip Mesa driver`、
    `driverInfo = Mesa 26.3.3`、`apiVersion = 1.3.363`；
  - Xorg log：`AIGLX: Loaded and initialized msm`、`modeset(0): [DRI2] VDPAU driver: msm`。
* 备注：Mesa 26.3.3 只装在设备 live rootfs 的 `/usr`（ldconfig 后覆盖 dpkg 的 25.0.7 文件）。
  重新 deploy rootfs tar 会回到 25.0.7（需再跑 `tools/m12-mesa-build-on-device.sh`，或以后烘进镜像）。
  设备上保留着 `/root/mesa-build`（源码+构建目录）和 /swapfile，重跑只需 `ninja install`。
* 已知小告警（不阻塞）：dmesg `devfreq 3d00000.gpu: Couldn't update frequency transition information.`（偶发）、
  开机早期 `arm-smmu 15000000.iommu: Unhandled context fault ... SID=0x800 iova=0xb820d800`（splash 扫描期，早于本次 GPU 改动）。

## 5. Mesa 26.3.3 烘进 rootfs 镜像（已完成 ✅，2026-12-27 14:2x）

* 做法：把设备上 `DESTDIR=/root/mesa-stage ninja install` 的产物做成过滤后的 overlay tar
  `out/mesa/mesa-26.3.3-arm64.tar.gz`（约 10.4 MB，sha256 `192337995fe2…`），
  `tools/build-sky-debian.sh` 在打 rootfs tar 前解包进镜像（`tar --no-same-owner -xzpf … -C "$root"`）。
  内容（57 项）：
  `libgallium-26.3.3.so`、`libGLX_mesa.so.0*`、`libEGL_mesa.so.0*`、`libgbm.so.1*`、`libvulkan_freedreno.so`、
  `dri/libdril_dri.so` + `*_dri.so` 符号链接（含 `msm_dri.so`/`kgsl_dri.so`）、**`gbm/dri_gbm.so`**、
  `share/vulkan/icd.d/freedreno_icd.aarch64.json`、`share/drirc.d/00-{mesa,msm,turnip}-defaults.conf`、
  `share/glvnd/egl_vendor.d/50_mesa.json`。
  `build-sky-debian.sh` 里还加了校验：overlay 没有 `usr/lib/aarch64-linux-gnu/gbm/dri_gbm.so` 就 die
  （注意不要用 `tar … | grep -qx`：脚本是 `pipefail`，grep -q 提前退出会让 tar 吃 SIGPIPE 误报失败，要用 `grep -x … >/dev/null`）。
* ⚠️ 第一次烘的时候漏了 `gbm/dri_gbm.so`（Mesa 26 的 GBM 后端），结果新 rootfs 里 **lightdm 起不来**：
  Xorg modesetting → glamor 加载时直接 segfault（`/var/log/Xorg.0.log`: `Loading sub module glamoregl` 后
  `Caught signal 11`；`journalctl -u lightdm` 里 restart counter 5 后 failed）。把 Mesa 26 的 `gbm/dri_gbm.so`
  补进去（或从旧 rootfs `/mnt/sda21/skyroot.old-*/root/mesa-stage/...` 拷）→ `systemctl restart lightdm` 即恢复
  （`AIGLX: Loaded and initialized msm`）。已把 gbm 加进 overlay 并重建 rootfs。
* 新 rootfs 验收（deploy → sky-reboot-fastboot → fastboot boot，日志
  `logs/20261227-14*-verify-baked-rootfs.txt`、`-verify-baked-vulkan.txt`）：
  `lightdm active`；Xorg `modeset(0): [DRI2] DRI driver: msm` + `AIGLX: Loaded and initialized msm`；
  `glxinfo -B`: freedreno / **FD613** / 26.3.3 / **Accelerated: yes** / GL 4.6 / GLSL 4.60；
  `vulkaninfo --summary`: **Turnip Adreno (TM) 613** / Mesa 26.3.3 / 1.3.363；
  `vkmark` 单轮 **Score 919**（FPS 770–1344）。
* 备注：rootfs 里 dpkg 数据库仍写 `libgl1-mesa-dri 25.0.7`（文件已被 overlay 覆盖，属预期；
  以后 `apt upgrade mesa` 会盖回 25.0.7，届时需重装 overlay）。设备端 `apt` 装的 `vkmark`/`vulkan-tools` 只是测试用，
  新 rootfs 默认没有（`glxinfo/glxgears` 来自基础镜像的 `mesa-utils`）。
* 旧 rootfs（含 `/root/mesa-build` 源码与依赖）在 `/mnt/sda21/skyroot.old-<时间>`（需要 `mount /dev/sda21 /mnt/sda21`）。

## 6. vkmark 压测（稳定性 / 温度 / 功耗，2026-12-27 14:09，日志 `logs/20261227-1409-vkmark-stress.txt`）

* 条件：设备在 Linux（Mesa 26.3.3 + Turnip，Xorg 跑在 card1/modeset，电池 100% 且接着 USB 充电），
  先空载采 15 s，再 `vkmark --run-forever` 跑 120 s（`timeout 120` 结束，rc=124 预期），后冷 15 s，
  每秒采样 GPU 频点 / 温度 / USB 电流等（144 个采样点）。
* **稳定性**：120 s 全程无 GPU fault/hang、无 dmesg 报错、X/lightdm 存活（`glxinfo` 仍 FD613）、
  无重启（uptime 连续）；vkmark 结束 Scores **444**（场景 FPS 339–795）；GPU 频点全程 **955 MHz**
  （114/114 个 stress 采样；空载 340 MHz）。
* **温度**：`gpu-thermal` 空载 30.5 °C → 压测平均 35.9 °C、最高 **38.3 °C**；`cpu6-1-thermal` 31.4 → 35.3/36.6 °C
  （远低于限值，无降频；频点直方图只有 955 MHz）。
* **功耗**：`qcom-battmgr-bat` 的 `power_now` 恒为 60.8 W（充满+充电时不可用，battery current=0）；
  可用的量是充电输入 `qcom-battmgr-usb`：idle 平均 **375 mA**（~1.93 W @5.14 V）→ 压测平均 **580 mA**、最高 630 mA
  （≈ +1.05 W 输入增量，含充电策略影响，只是粗略量级）；冷后回到 378 mA。
  想精确量整机功耗需要断开/绕开充电或读 PMIC/电量计（后续 M13 可做）。
