# M10 — 用户态：NetworkManager、zram、Xfce 桌面

状态：**完成**（2026-12-26）。冷启动自动进入 Xfce 桌面（LightDM 自动登录），NetworkManager 管理 `wlan0`，zram（zstd）swap 工作。

## 1. 改动内容

### 内核配置（`tools/build-sky.sh`）
- `CONFIG_ZRAM=y`、`CONFIG_ZRAM_BACKEND_ZSTD=y`、`CONFIG_ZRAM_BACKEND_LZO=y`（默认 lzo-rle，运行时由 generator 选 zstd）；校验列表加 `ZRAM ZRAM_BACKEND_ZSTD`。
- 说明：`CONFIG_CRYPTO_ZSTD` 仍是 `m`，但 zram 的 zstd backend 直接用 `lib/zstd`（builtin），不依赖 crypto API。启动日志里 `zram_generator::generator: modprobe "crypto-zstd" failed, ignoring` 无害，`zramctl` 显示算法 `zstd`。

### rootfs 包（`tools/build-sky-debian.sh`，tar.zst 92 MB → 580 MB）
- 网络/内存：`systemd-zram-generator`、`network-manager`、`network-manager-gnome`、`sudo`、`polkitd`
- 图形/桌面：`xserver-xorg-core`、`xserver-xorg-input-libinput`、`xinit`、`x11-xserver-utils`、`x11-utils`、`libgl1-mesa-dri`、`mesa-utils`、`dbus-x11`、`desktop-file-utils`、`xdg-utils`、`gvfs`、`gvfs-backends`、`lightdm`、`lightdm-gtk-greeter`、`xfce4`、`xfce4-terminal`、`mousepad`、`ristretto`、`xfce4-taskmanager`、`xfce4-screenshooter`、`xfce4-power-manager`、`xfce4-notifyd`、`thunar-archive-plugin`、`file-roller`、`onboard`
- 字体/应用：`fonts-noto-cjk`、`fonts-dejavu-core`、`fonts-noto-color-emoji`、`firefox-esr`、`git`、`vim`、`nano`、`less`、`unzip`、`zip`、`htop`、`tmux`、`curl`、`wget`

### 用户 / 登录
- 新用户 `sky`（uid 1000，密码 `sky`；组 `sudo,video,render,netdev,audio,input,plugdev,dialout,nopasswdlogin`）。
- LightDM 自动登录：`/etc/lightdm/lightdm.conf.d/10-sky.conf`（`autologin-user=sky`、`autologin-session=xfce`、`user-session=xfce`）。
- 默认 target 改为 `graphical.target`；root 的串口自动登录与 SSH 保持不变。
- 桌面菜单新增 **Reboot to Android**（`/usr/share/applications/sky-reboot-android.desktop` → `sudo /usr/local/sbin/sky-reboot-android`，`/etc/sudoers.d/sky-reboot` NOPASSWD）；脚本做安全重启绕法（解绑 nt36xxx-ml、fb0 blank、sleep、sync、`reboot -f`）。

### NetworkManager（wlan0 归 NM，usb0 不管）
- `/etc/NetworkManager/conf.d/10-sky.conf`：`dhcp=internal`、`wifi.scan-rand-mac-address=no`、`wifi.powersave=2`（保持关省电的延迟修复）、`[ifupdown] managed=false`，`usb0`/`p2p0`/`wifi-aware0` 设为 `managed=0`（usb0 的 192.168.7.1/24 + udhcpd 由 `sky-usb-ncm.service` 自管）。
- 启用 `NetworkManager.service`；`wpa_supplicant.service` 仍 disabled，NM 通过 D-Bus 激活 `fi.w1.wpa_supplicant1` 自己拉起 wpa_supplicant。
- `sky-wifi-load.sh`：删掉原来的 wpa_supplicant + udhcpc 段；现在只负责 WPSS/icnss2/wlan 加载、`wlan0 up`、`power_save off`，然后写日志 "wlan0 left to NetworkManager"。

### zram
- `/etc/systemd/zram-generator.conf`：`[zram0] zram-size = ram`、`compression-algorithm = zstd`、`swap-priority = 100`、`fs-type = swap`
- `/etc/sysctl.d/60-sky-zram.conf`：`vm.swappiness=100`、`vm.page-cluster=0`

## 2. 真机验证（`fastboot boot out/sky-debian/sky-debian-boot-v4.img` 冷启动）

- 内核：`zram: Added device: zram0`；`zram0: detected capacity change from 0 to 2359296`；`Adding 1179644k swap on /dev/zram0. Priority:100`。
- `swapon`/`zramctl`：`/dev/zram0` 1.1G，`ALGORITHM zstd`，`PRIO 100`；`free -m`：total 1152 MB，桌面空闲 used ≈ 420–500 MB，available ≈ 640–730 MB，swap 用了几 MB。
- 服务：`NetworkManager`、`lightdm`、`bluetooth`、`sky-bt`、`sky-adsp`、`sky-wifi`、`systemd-zram-setup@zram0` 全部 `active`；`systemctl get-default` → `graphical.target`；到 graphical.target 用时 47.6 s（用户态 46.1 s，主要等 sky-wifi 加载 WPSS/FW）。
- NetworkManager：`nmcli 1.52.1`；`nmcli device status`：`wlan0 wifi disconnected`（受管）、`p2p-dev-wlan0`、`usb0 ethernet unmanaged`；`nmcli device wifi rescan` + `list` 列出周围 AP（如 `TP-Link_FD8924G` 信号 94 WPA2、`JCOM_JYEI`、`Buffalo-G-4980-WPA3`(WPA3)、`F660A-ynvm-G`(WPA1/WPA2)、`IPCAM-371982` 等）；`iw dev wlan0 scan` 正常；`rfkill`：`hci0`/`phy0` 均未阻塞；`nmcli radio`：WIFI enabled。
  - 连真实 AP 未做（没有凭据）：`nmcli device wifi connect "<SSID>" password "<密码>"` 或右上角 nm-applet / `nmtui`。
- 桌面：Xorg `:0` 自动选 `modesetting`（`/dev/dri/card1`，msm_dpu）；`glamor` 在 llvmpipe 上被拒绝 → 走软件渲染；`xfce4-session`/`xfwm4`/`xfdesktop`/`xfce4-panel`/`nm-applet` 以用户 `sky` 运行；`DISPLAY=:0` 截屏两张验证渲染正常：
  - 竖屏 `1080x2460`：Xfce 面板（Applications 菜单、通知区、时钟、网络/电源图标）+ 桌面图标 + 底部 Dock；
  - 横屏（`xrandr --output DSI-1 --rotate left` 后 2460x1080）：最大化 `xfce4-terminal` 窗口，标题栏、面板任务项、`sky@sky:~$` 提示符渲染正确。
- 默认横屏 + 触摸坐标修正：LightDM `display-setup-script=/usr/local/sbin/sky-display-setup` 在登录前执行 `xrandr --output DSI-1 --rotate left`（xrandr 手册：left = 画面逆时针旋转 90°）；X11 不会自动旋转绝对坐标输入，所以在 `/etc/X11/xorg.conf.d/30-sky-touch-rotate.conf` 用 libinput `InputClass` 的 `Option "CalibrationMatrix" "0 -1 1 1 0 0 0 0 1"`（把竖屏原生触摸 `(u,v)` 映射为横屏 `X=1-v, Y=u`）。Xorg 日志确认：`Applying InputClass "Sky Novatek touchscreen (landscape)"` + `Option "CalibrationMatrix" "0 -1 1 1 0 0 0 0 1"`。
- 输入：libinput 识别 `Novatek NT36XXX Touchscreen`（`event0`，XINPUT TOUCHSCREEN id 7）与 `gpio-keys`（键盘）。
- 触摸修复（2026-12-26 晚）：LightDM 在 ~7.8 s 旋转 DSI 输出时触发一次面板 disable/prepare/enable 周期，`nt36xxx_internal_pm_suspend()` 会 `cancel_delayed_work_sync(&ts->work)` 取消尚未到期的首次固件下载（`NT36XXX_FIRST_INIT_MS = 14 s`），而 `panel_enabled()` 只在 `ts->init_once` 为真时重排该 work（首次下载未完成时它是 false），于是触摸 IC 一直停在复位态、IRQ 计数为 0。驱动新增 `panel_cycle` 标志（`panel_disabling`/`panel_unpreparing` 置位），`panel_enabled` 在 `init_once || panel_cycle` 时都重排 40 ms 后的初始化工作；实测开机 5.4 s 面板 enable → 5.6 s 重新下载固件 → 6.5 s `Touch IC fw loaded ok`，触摸从开机就可用（无需手动 `echo 1 > /sys/bus/spi/devices/spi0.0/sky_reinit`）。
- 应用冒烟：`firefox-esr 153.9.0esr`（headless 截图正常）；`xfce4-terminal`、`thunar`、`onboard` 可启动。

## 3. 已知限制 / 后续
- 屏幕圆角/挖孔/密度参数与 HiDPI 方案见 `docs/display-corners-hidpi.md`（含 X11 XShape 圆角遮罩工具 `tools/sky-corners.py`，110 px 半径）。
- 没有硬件 GL（M12 GPU）：glamor 被拒 → shadowfb/llvmpipe，1080x2460 竖屏拖窗略慢；横屏更顺。GPU 驱动就绪后自动受益。
- 旋转：默认已是横屏（`--rotate left`）+ 匹配的触摸校准矩阵；若想换回竖屏或反向横屏，需要同时改 `sky-display-setup` 的 xrandr 参数与 `30-sky-touch-rotate.conf` 的矩阵并重启 LightDM（`xinput` 包未装，不能运行时热改）。
- 中文界面：只有 `C.UTF-8`（没装 `locales` 包），中文内容显示正常（Noto CJK），UI 语言是英文；要中文界面需加 `locales` 并生成 `zh_CN.UTF-8`。
- 无音频（M11）；无自动熄屏/休眠策略（xfce4-power-manager 在跑，默认不熄屏）。
- xfdesktop 把 sda 各小分区显示成 "xx MB Volume" 图标（udisks2 自动枚举），可在桌面设置里关掉显示卷。
- `zram-generator` 启动时的 `modprobe "crypto-zstd" failed, ignoring` 无害（见上）。

## 4. 使用方式
- 进 Linux 桌面：
  ```
  adb reboot bootloader
  fastboot boot D:\redmi125g\out\sky-debian\sky-debian-boot-v4.img
  ```
  约 45–50 秒后自动登录 Xfce（用户 `sky`，密码 `sky`）。root SSH / 串口自动登录照旧（usb0 192.168.7.1）。
- 回 Android：桌面菜单 Applications → System → **Reboot to Android**，或终端/SSH 执行 `sudo sky-reboot-android`（NOPASSWD）或直接 `sky-reboot-android`（root）。
- 连 Wi-Fi：桌面右上角 nm-applet，或 `nmcli device wifi list` / `nmcli device wifi connect "<SSID>" password "<密码>"` / `nmtui`。
- 相关文件：`tools/build-sky.sh`、`tools/build-sky-debian.sh`、`rootfs/debian/etc/NetworkManager/conf.d/10-sky.conf`、`rootfs/debian/etc/systemd/zram-generator.conf`、`rootfs/debian/etc/sysctl.d/60-sky-zram.conf`、`rootfs/debian/etc/lightdm/lightdm.conf.d/10-sky.conf`、`rootfs/debian/usr/local/sbin/sky-wifi-load.sh`、`rootfs/debian/usr/local/sbin/sky-reboot-android`、`rootfs/debian/usr/share/applications/sky-reboot-android.desktop`、`rootfs/debian/etc/sudoers.d/sky-reboot`。
