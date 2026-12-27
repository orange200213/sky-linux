# M13 电源与稳定性 — 范围 / 目标 / 需要配合的事项

起点（2026-12-27 14:4x，M12 完成后的状态）：内核 7.3 + 补丁 0005–0015、Mesa 26.3.3（已烘进 rootfs）、
`/sys/power/state = freeze mem disk`、`mem_sleep = s2idle [deep]`、cpufreq schedutil 正常（cpu0/4/7 都跑在
1.48–1.50 GHz 空载）、cpuidle 有 `WFI` 和 `cpu-sleep-0-0`、thermal cooling device 有 cpufreq-cpu0/cpu6 与
devfreq-3d00000.gpu、zram swap(1.2G)、`/sys/fs/pstore` 空、无 `/sys/class/rtc/rtc0`（`CONFIG_RTC_DRV_PMK8350` 没开）、
`CONFIG_QCOM_WDT=m`（未编进 rootfs）。

## 一、整机功耗读数（先解决这个）

### 现状 / 踩过的坑
| 来源 | 结果 |
|---|---|
| `/sys/class/power_supply/qcom-battmgr-bat/power_now`；hwmon `power1_input` | **恒 60.8–62.1 W（不可用）**。驱动 `qcom_battmgr.c` 直接透传 ADSP 的原始 `BATT_POWER_NOW`/`status.rate*1000`，满电+充电时就是垃圾值 |
| `qcom-battmgr-bat/current_now` | 满电+充电时为 **0**（电池无电流） |
| `charge_control_start/end_threshold` | **这台没暴露**（该属性只在别的 variant 的属性表里；我们的 bat attrs 没有 charge_control_*）→ 没法用阈值让充电停掉 |
| `qcom-battmgr-usb/input_current_limit` 写 100000 / 0 | **ADSP 忽略**（写入返回成功但读回仍 2000000、USB 电流不变） |
| PMIC 直读（spmi-adc5 / vm-bms） | `CONFIG_QCOM_SPMI_ADC5` 未开、DTS 无 BMS 节点（电量计/充电器在 ADSP `charger_pd` 服务里，PMIC 只有 pmk8350 vadc 测温档）；走这条路要新加 ADC5 配置 + PM6450 通道，暂缓 |
| `qcom-battmgr-usb` 的 `voltage_now × current_now` | **可用**（充电输入电流，ADSP 上报，5.2 V × 375 mA ≈ 1.95 W 空载；vkmark 时 580 mA ≈ 3.0 W）——只能做相对比较，含充电损耗/充电策略 |

### 采用的方法
1. **电池放电测真实整机功耗**（主）：**拔掉 USB 充电线**，设备用电池跑，读 `qcom-battmgr-bat` 的
   `voltage_now`（µV）与 `current_now`（µA，**带符号**，放电应为负）→ `P = U × I`；同时看 `power_now` 在放电态是否变正常。
   WiFi SSH 不依赖 USB，拔线不影响操作（USB gadget NCM 会断，用 WiFi 即可）。
2. **充电状态下的相对比较**（辅）：`qcom-battmgr-usb` 的 `U × I`（如上，已有 vkmark 数据）。
3. 可选后续补丁：在 `qcom_battmgr` 里把 `POWER_NOW` 改成 `V × I` 计算（不再透传 ADSP 垃圾值）或上报
   `charge_behaviour` / 让 `input_current_limit` 生效——等有放电数据后再定。

### 工具
`tools/m13-power-monitor.sh`（已上传到设备 `/tmp/m13-power-monitor.sh`）：1 Hz 采样 csv（电池 V/I/P、USB V/I、
GPU 频点、gpu/cpu6 温度、loadavg）并输出均值/最大值。已充电态冒烟：`usb-in 5.19 V × 376 mA = 1.95 W`，
battery `current_now=0`，raw `power_now=62.08 W`（确认垃圾）。

**待做**：用户拔 USB → 空载 30 s → `vkmark --run-forever` 30–60 s → 插回；得到电池侧空载/负载 W 与整机功耗目标。

### 实测结果（2026-12-27 14:38，拔掉 USB 线，电池放电；`logs/20261227-1438-battery-discharge.txt`）

| 状态 | 电池 V | 电池 I（带符号） | 整机功耗 P=U·I | GPU 频点 | gpu-thermal | cpu6-thermal |
|---|---|---|---|---|---|---|
| 空载 30 s（桌面/lightdm/WiFi 连着，GPU 340 MHz） | 4.341 V | −414 mA | **1.80 W** | 340 MHz | 26.4 °C（max 26.6） | 27.3 °C |
| `vkmark --run-forever` 40 s（score 911） | 4.299 V | −644 mA | **2.77 W**（比空载 +0.97 W） | 940 avg / 955 max | 31.2 °C（max 31.9） | 32.2 °C（max 33.3） |
| 结束空载 15 s | 4.325 V | −436 mA | 1.88 W | 381 avg | 27.8 °C | 28.7 °C |

* 结论：**空载 ≈1.8 W、GPU 满载（955 MHz）≈2.8 W**；GPU 负载增量 ≈ **+1.0 W**（与此前充电输入侧 375→580 mA 的
  +1.05 W 增量一致，互相印证）。电量 99% 全程未变可见范围。
* `qcom-battmgr-bat power_now`（ADSP 原始值）在放电时同样是垃圾：空载 57.6 W、压测 50.6 W、结束 46 W（与真实负载反向）。
  → 功耗测量用 `voltage_now × current_now`（µV×µA→W），电池放电态电流为负。
* 充电状态下作为参考：USB 输入 `5.19 V × 376 mA ≈ 1.95 W`（空载） / `580 mA ≈ 3.0 W`（vkmark），含充电损耗。
* 工具：`tools/m13-power-monitor.sh`（已修正 P=U*I 单位打印；`-2.77 W` 之类为放电）。

### M13 功耗基线四点（电池放电，USB 拔掉；2026-12-27 14:38 / 14:41 两次实测）

| # | 场景 | 电池 V | 电池 I | **整机功耗** | GPU 频点 | gpu-thermal | cpu6-thermal | 备注 |
|---|---|---|---|---|---|---|---|---|
| 1 | 空载（X 桌面已起、无其它负载，30 s） | 4.341 V | −414 mA | **1.80 W** | 340 MHz | 26.4 °C | 27.3 °C | `logs/20261227-1438-battery-discharge.txt` |
| 2 | 桌面空闲（xfce4-session/xfwm4/xfce4-panel/xfdesktop 在跑，60 s） | 4.322 V | −421 mA | **1.82 W** | 340 MHz | 25.9 °C | 26.7 °C | `logs/20261227-1441-battery-discharge2.txt` |
| 3 | `vkmark --run-forever`（Turnip Vulkan，40 s 采样，score 911） | 4.299 V | −644 mA | **2.77 W** | 940 avg / 955 max | 31.2 °C（max 31.9） | 32.2 °C（max 33.3） | 同上第一次日志 |
| 4 | `glmark2-es2`（freedreno GLES，90 s 连续采样；完整套件 >150 s 没跑完 rc=124，FPS 531–680） | 4.273 V | −677 mA | **2.89 W** | 955 MHz 全程 | 33.1 °C（max 33.6） | 33.4 °C（max 34.6） | `logs/20261227-1441-battery-discharge2.txt` |

* 每个场景结束后空载回落到 ~1.88–1.90 W；电量 99%→98%（测试期间）。
* 结论：**桌面空闲 ≈1.8 W**；图形满载（GPU 955 MHz）≈ **2.8–2.9 W**，比空闲多 ~1.0–1.1 W
  （vkmark +0.97 W、glmark2 +1.07 W，与充电时 USB 输入电流 375→580 mA 的 +1.05 W 一致）。
  温度：满载 gpu ≤33.6 °C、cpu6 ≤34.6 °C，无降频（全程 955 MHz）。

## 二、M13 范围与目标

1. **功耗测量 & 基线**（上面）：放电空载 / 负载（vkmark、glmark2-es2、idle desktop）整机 W；记录到 HANDOFF。
2. **suspend / resume**：
   - 先试 `echo s2idle > /sys/power/mem_sleep; echo mem > /sys/power/state`（s2idle 比 deep 温和），再试 deep；
   - 唤醒源：电源键（`pmk8350` pon 已有 `pmk8941-pwrkey`? 需要确认 input 设备名）；RTC 唤醒要加 `CONFIG_RTC_DRV_PMK8350=y` + dts；
   - 唤醒后验证：屏幕亮（面板 prepare/unprepare）、触摸、WiFi 自动重连/SSH 通、音频（播放测试音）、蓝牙、USB（插拔）；
   - 测 suspend 期间掉电（%/h 或 mW）；
   - 目标：至少 s2idle 可睡可醒（电源键唤醒），WiFi/触摸/屏幕/音频恢复；deep 若可行更好。
3. **`reboot -f` / `poweroff` hang 根因**：目前 `sky-reboot-android` / `sky-reboot-fastboot` 靠 unbind Novatek 触摸 +
   `fb0/blank=4` 绕开；查清卡在触摸 SPI 卸载还是面板 health work，给驱动加 `.shutdown`/停 IRQ/取消 work，
   让普通 `reboot`、`poweroff`、`systemctl reboot` 都不再需要绕法（也不影响 fastboot 那条 nvmem 路）。
4. **CPU/GPU DVFS 与温控**：schedutil/OPP 复核；GPU devfreq `simple_ondemand` + 那条
   `devfreq 3d00000.gpu: Couldn't update frequency transition information` 告警查一下；cpuidle 只有 WFI/power-down
   （可考虑开 `CONFIG_CPU_IDLE_GOV_TEO`）；thermal zone/cooling 已在，压测时确认不降频；记录空闲/满载温度。
5. **看门狗 & 崩溃留存**：`CONFIG_QCOM_WDT=m` 未装 → 改 builtin/编进 rootfs；确认 ramoops/pstore 可用
   （dts 有没有 ramoops 节点待查；pstore 现在空）；`panic=15` 行为确认。
6. **稳定性 soak**：30–60 min 混合负载（vkmark/glmark 循环 + 音频播放 + WiFi + 蓝牙连接），每隔几分钟记
   dmesg 异常/温度/频点；目标 0 GPU/SMMU fault、0 hang、0 重启。
7. 收尾：把工具（power monitor、suspend 测试脚本）放进 `tools/`、`docs/m13-handoff/HANDOFF.md` 记录数据与结论。

## 三、需要用户配合的地方

| # | 事项 | 说明 |
|---|---|---|
| 1 | **拔掉 USB 充电线 60–90 秒** | 测电池放电真实功耗（空载 30 s + vkmark 30–60 s），测完插回。WiFi SSH 不掉，USB NCM 会断（不影响） |
| 2 | **suspend/resume 物理按键** | 我 `echo mem` 后设备会黑屏/停住：需要你按一下**电源键**唤醒；若 30 s 没反应/黑屏不亮，长按电源键强制重启（会回 Android，我再 `fastboot boot` 回来）。测试期间请在旁边 |
| 3 | 唤醒后的物理确认 | 屏幕亮/触摸可用/耳机或喇叭有声音（我用 `speaker-test` 放音）、WiFi 我能自己验 |
| 4 | `reboot` / `poweroff` 测试确认 | 修完 `reboot -f` hang 后，需要你确认设备确实重启到 Android / 关机再开机正常（不会停在半路） |
| 5 | 发热/掉电体感反馈 | soak 或放电时摸一下后盖温度、看大致掉电速度是否合理 |

（不需要你做的：拔插 USB 之后的所有 sysfs/日志采样、脚本、补丁、构建、部署我来。）
