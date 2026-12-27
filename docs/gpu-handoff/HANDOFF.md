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
