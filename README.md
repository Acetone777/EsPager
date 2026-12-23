# ESP32-S3 + Nokia 1100 — Universal OpenWrt / PC / iPhone remote

An ESP32-S3 SuperMini with a Nokia 1100 LCD (PCF8814, 96×65) as a small universal control display:

- OpenWrt router status and control (Tailscale, Steer, clients, Warp/VPN, CPU/RAM).
- Windows PC over the local network: notifications to the display, power off/reboot/sleep/lock, media keys, Wake-on-LAN.
- iPhone over Bluetooth: media keys and camera shutter through a BLE HID keyboard, and iPhone notifications through Apple's Notification Center Service (ANCS) over the same encrypted link.
- All features run at the same time: Wi-Fi status polling, web UI, PC control, and BLE.

## Features

### OpenWrt
- Tailscale peers online/total, Steer warn/fail and on/off, DHCP client count.
- Warp and VPN (zmwarp / zm_vpn2) up/down status, IP and RX/TX speed in MB/s.
- CPU load % and RAM usage % on one line.
- Main screen (8 lines max) shows in order: OpenWrt header, Tailscale peers/clients, Steer state, router CPU/RAM, PC status, PC CPU/GPU temperatures, iPhone battery, device battery, then optional lines (VPN, WAN, uptime) while free lines remain. Toggle each item in the web UI.
- Details screen with all values, interface names, IPs, PC/BLE state.
- Menu actions: Steer OFF/ON, router reboot.
- AP mode for Wi-Fi setup (`http://192.168.4.1`), including Wi-Fi scan.
- Reset Wi-Fi by holding UP+DOWN for 10 s (or 2 s at boot).
- Settings stored in NVS.

### Windows PC (LAN)
- `pc_agent.py` runs on the PC and listens on HTTP port 8765.
- The agent starts automatically at Windows logon: registry value `ESP32RemoteAgent` in `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` runs `pythonw.exe pc_agent.py --port 8765` hidden. Log file: `pc_agent.log` in the project folder.
- Windows toast notifications (Telegram, browsers, apps, etc.) are captured automatically through the Windows notification listener and sent to the device. The device IP is registered by the device itself (`GET /hello?ip=...` after discovery) and stored in `esp32_ip.txt`.
- The device finds the PC in the local network by itself (UDP discovery) and checks it every 8 s. The main screen shows a PC line: `ПК <ip>` when the agent answers, `ПК нет связи` when it does not, `ПК не найден` before the first discovery.
- PC in another network: UDP broadcast does not cross routers. Add its broadcast address (e.g. `192.168.2.255`) or its IP to **Extra find addresses** in the web UI. Also the agent announces its IP to the device by unicast UDP (port 8767) every 5 s, so the device follows the PC IP automatically even across networks once the agent knows the device IP (`--esp32` or a previous `/hello`).
- PC temperatures: the agent reports CPU/GPU temperatures in `/status` (`cpu_temp`, `gpu_temp`, `-1` when unknown). CPU is the max ACPI thermal zone temperature (`MSAcpi_ThermalZoneTemperature`). GPU is read from the NVIDIA driver (`nvml.dll`) and, when that gives nothing, from the AMD driver (`atiadlxx.dll`, ADL Overdrive5). The device shows them as `ПК cpu36C gpu36C` (the LCD line is short, so there is no space before the number).
- Device menu actions:
  - PC shutdown, PC reboot (with confirmation)
  - PC sleep, PC lock
  - PC play/pause, next, prev, volume up/down
  - PC wake (Wake-on-LAN magic packet to the configured MAC)
- Notifications: post to the device at `http://<esp32-ip>/notify` with `title`, `msg`, `src` (form or JSON).
  - Helper: `python pc_notify.py <esp32-ip> "Title" "Text"`
  - `pc_agent.py --esp32 <esp32-ip>` also accepts `POST /notify` and forwards it to the device.

### Telegram bot
- Set **Bot token** (from `@BotFather`) and **Your chat ID** in the web UI (Telegram bot section). Only that chat can control the device.
- Send `/start` or `/menu` to the bot. The menu mirrors the device: OpenWrt, ПК (Windows), iPhone (BLE), Уведомления, Система. Categories open submenus; dangerous actions ask for confirmation.
- The device polls `getUpdates` over HTTPS every ~2.5 s when the token and chat ID are set. Polling is skipped if Wi-Fi is down or free heap is below 70 KB. No long polling: the bot answers only while the device is on and online.
- After **Полный сброс** the token and chat ID are erased too.

### iPhone (Bluetooth)
- The device advertises a BLE HID keyboard named `ESP32-Remote`, plus an ANCS service solicitation so iOS offers to share notifications.
- The iPhone connects to the device as a HID host; over that same link the ESP32 acts as a GATT client and reads iPhone notifications through ANCS.
- iPhone notifications appear on the screen and in the Notifications list together with LAN/PC notifications. Cyrillic and Latin text are shown as real characters on the Nokia LCD (UTF-8; uppercase and lowercase Cyrillic have separate glyphs; emoji and unsupported symbols are skipped).
- iPhone battery level is read through the BLE Battery Service (`0x180F`, characteristic `0x2A19`) every 30 s and shown as `iP АКБ 93%` (`--` when the iPhone is not connected).
- Menu actions: iPhone play/pause, next, prev, camera shutter, volume down, mute.
- `iP shutter` sends Volume Up; in the iOS Camera app this works as a remote shutter.
- Disable BLE in the web UI if not needed.

## Hardware

| LCD Nokia 1100 | ESP32-S3 SuperMini |
|---|---|
| 1 RESET | GPIO 7 |
| 2 SCE | GPIO 8 |
| 3 GND | GND |
| 4 SDIN | GPIO 9 |
| 5 SCLK | GPIO 10 |
| 6 VDDI | 3.3 V |
| 7 VDD | 3.3 V |
| 8 LED+ | GPIO 6 (100 Ω) or 3.3 V |
| 9 unused | not connected |

Power the display from 3.3 V only. Do not apply 5 V.

Device battery level (shown on the main screen in place of the Warp line): connect the B+ pad to GPIO 1 through a 100 kΩ resistor, and GPIO 1 to GND through another 100 kΩ resistor (plus a 100 nF capacitor from GPIO 1 to GND). The divider halves the cell voltage (4.2 V max -> 2.1 V), so the pin stays within the 3.3 V ADC limit. The display shows `АКБ 87% 3.9В`. Percent comes from a Li-ion discharge curve calibrated under the device load (3.65 V = 0%, 4.15 V = 100%; a loaded cell is already empty at 3.65 V here), and the voltage is a median of 9 ADC reads. To show the charge state, connect the CHRG pin of the TP4054 charger to GPIO 3 with a 10 kΩ pull-up to 3.3 V: CHRG is open drain and goes LOW while charging. While charging the shown percentage holds the value from before the cable was plugged in and grows by 1% every 3 minutes; if the device boots while charging, it starts from voltage minus 0.10 V. The cell voltage during charge says little about the real level: the charger lifts it to 4.0 V and more in minutes, while the capacity fills for hours. When the cable is removed, the percentage is measured from the voltage again. Charging is detected by voltage alone: +0.06 V or more above the unloaded level switches `ЗАР` on, and a drop of 0.06 V from the highest voltage seen while charging switches it off (the cable is out). The CHRG pin is not used for this, because it can stay low and would keep `ЗАР` on after the cable is removed. The unloaded level is stored in NVS every 5 minutes, so a boot with the charger already plugged in still sees the step. If the level is below 5% and no charger is connected, the device shows `АКБ разряжена` and goes to deep sleep instead of booting, so a flat cell cannot cause a boot loop. It re-checks the voltage for 3 seconds first and stays on if the charger appears. Any button wakes it again, and so does plugging in the charger (CHRG goes LOW on GPIO 3, which is also an ext1 wake pin). Without the divider the line shows `АКБ --`.

Buzzer / small speaker (notifications): connect it directly between GPIO 12 and GND. Use a passive piezo buzzer or a small 8 Ω speaker with a 100–220 Ω resistor in series (keeps the pin current in limits). Do not use an active (DC) buzzer — it cannot play tones. Enable or disable it in the web UI ("Beep on new notification"). It plays three beeps (2093 Hz, 2794 Hz, 2093 Hz; 150–180 ms each) for each new notification (PC, LAN or iPhone). The sound is generated directly by the LEDC PWM; a new beep is skipped while one is already playing, so the sound stays clean. For maximum loudness use a passive piezo buzzer (its resonance is usually 2–4 kHz) or a speaker with a low-value series resistor (47–100 Ω) — a smaller resistor gives more current and a louder sound, but do not go below 47 Ω.

Buttons (common to GND, INPUT_PULLUP):

| Button | GPIO |
|---|---|
| UP | 4 |
| DOWN | 5 |
| OK | 11 |

Notification buzzer/speaker: GPIO 12 and GND (direct connection, passive piezo or speaker with series resistor).

## Router setup (OpenWrt)

Copy `router/status.sh` and `router/action.sh` to `/www/cgi-bin/` on the router and make them executable, or use `setup_router.exe` (or `setup_router.ps1`).

- `status.sh` returns JSON status.
- `action.sh?cmd=steer_off` / `steer_on` / `reboot`.
- Use `remove_router.exe` to uninstall the scripts.

Steer actions run in the background, so they do not block HTTP requests and do not interfere with zapret-manager/steer updates.

## PC setup (Windows)

1. Install the notification listener packages (one time):
   ```
   python -m pip install winrt-Windows.UI.Notifications winrt-Windows.UI.Notifications.Management winrt-Windows.ApplicationModel
   ```
   Start the agent on the PC (it also starts by itself at logon via the `ESP32RemoteAgent` value in `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`):
   ```
   python pc_agent.py --port 8765
   ```
   Allow Python through the Windows firewall on the local network if asked. Check the log file `pc_agent.log`: lines `Toast capture: on`, `ESP32 registered: <ip>`, `PC agent on http://<pc-ip>:8765`.
   If toast capture says `access not allowed`, enable notifications for desktop apps in Windows Settings → Privacy & security → Notifications.
2. The device finds the PC by itself: `pc_agent.py` answers UDP discovery on port 8766, and the device saves the PC IP and MAC. Allow Python through the Windows firewall for UDP 8766 if asked.
   - The device searches at boot, every 2 minutes, and when a PC command fails (then it retries the command).
   - Menu: «ПК (Windows)» → «Найти ПК» searches again at once.
   - In the device web UI, **PC IP** and **PC MAC** can be left empty (auto find), or set by hand to override. **PC agent port** is 8765.
   - For a PC in another network put its subnet broadcast (e.g. `192.168.2.255`) or IP into **Extra find addresses**; allow UDP 8766 and 8767 through that PC's firewall.
3. To show a notification on the display:
   ```
   python pc_notify.py <esp32-ip> "Title" "Message"
   ```
   Or post to `http://<esp32-ip>/notify` from any script or app.

Note: Windows notifications are captured by the agent (`UserNotificationListener`, available on Windows 10 1809+). Only notifications that go through the Windows Notification Center (standard Windows toasts) are captured. Check what Windows exposes at any time: `http://127.0.0.1:8765/toasts`.

If notifications from an app do not arrive:
- Open Windows Settings → System → Notifications and make sure notifications for that app are **on** (and "Show in notification center" is on). Disabled apps send nothing that Windows can share.
- Chrome and OperaGX often have notifications turned off at Windows level (registry `HKCU\Software\Microsoft\Windows\CurrentVersion\Notifications\Settings\<app>` value `Enabled=0`); turn them on in Windows Settings or inside the browser site permissions.
- Some apps (for example Telegram Desktop) can show their own popup windows instead of Windows toasts. Turn on the "Windows notifications" option in the app settings, or notifications from that app are invisible to the system listener.
- Notifications that were already in the Notification Center before the agent started are skipped.
- Use `pc_notify.py`, the `/notify` endpoint, or `POST /notify` on the PC agent for manual notifications.

## iPhone setup (Bluetooth + ANCS)

1. If the iPhone was paired with an older firmware, remove `ESP32-Remote`: Settings → Bluetooth → `(i)` → Forget This Device. The old pairing has no ANCS permission.
2. Power on the device. It advertises `ESP32-Remote`.
3. On the iPhone: Settings → Bluetooth → `ESP32-Remote` → connect/pair.
4. Tap **Allow** when iOS asks to share system notifications with `ESP32-Remote`. If no prompt appears, open Settings → Bluetooth → `(i)` next to `ESP32-Remote` and enable **Share System Notifications**.
5. Open or receive a notification on the iPhone. It appears on the device screen for 8 seconds and is stored in the Notifications menu (source is the app name).
6. Use the device menu: `iP play/pause`, `iP next`, `iP prev`, `iP shutter`, `iP vol-`, `iP mute`.
7. For the camera: open the Camera app on the iPhone, then press `iP shutter` on the device.

Serial log lines for checking: `[ANCS] service not available yet`, `[ANCS] ready: waiting for iPhone notifications`, `[ANCS] notification uid=...`.

### iOS limitations (important)
- ANCS only works on a bonded, encrypted BLE link. The device pairs with Just Works + LE Secure Connections. If the iPhone forgets the device, pair again.
- The iPhone must be unlocked at least once after it boots. Apple: ANCS "is not guaranteed to always be present". After a reboot, unlock the iPhone once.
- iOS only sends notifications that it is allowed to show on the Lock Screen / Notification Center. Apps with disabled previews, or a chat that is open in the foreground on the iPhone, may send nothing.
- Notifications that already existed when the link was established (ANCS `PreExisting` flag) are skipped to avoid a burst of old messages. New notifications, and updates/removals of shown ones, are handled.
- ANCS permission is per pairing. After flashing new firmware, old bonds can mismatch: use Forget This Device on the iPhone and pair again.
- The BLE link stays connected while the device is powered. Wi-Fi/OpenWrt and PC functions run at the same time; BLE and Wi-Fi share the radio.

### Workaround if ANCS is not allowed
If ANCS is denied or unavailable (for example a managed iPhone), post notifications manually over Wi-Fi to `http://<esp32-ip>/notify` with `title`, `msg` and `src` (form or JSON). You can do this from an iOS Shortcut (Get Contents of URL, method POST) on the Home Screen, Share Sheet or Back Tap. Automatic capture of all iPhone notifications without ANCS is not possible on iOS: third-party apps and Shortcuts cannot read notifications from other apps; ANCS is the only supported system path.

## First-time Wi-Fi setup

On first boot (or after reset) the device starts an access point:

- SSID: `ESP32-Setup`
- Password: `12345678`
- Open `http://192.168.4.1`, enter Wi-Fi SSID/password and router IP, press Save.

Settings are stored in NVS.

## Reset Wi-Fi

Hold UP (GPIO4) and DOWN (GPIO5) for 10 seconds. Only the Wi-Fi config is cleared; the device reboots into AP mode. The same reset is available in the menu under «Система» → «Сброс Wi-Fi» (with confirmation). Holding both buttons for 2 seconds during boot also resets.

## Menu and buttons

- Main screen: live OpenWrt status. Short **OK** opens the menu.
- In any menu or submenu: **UP/DOWN** move the selection, short **OK** selects/runs an item.
- **Hold OK for about 0.7 s** exits/goes back: submenu → main menu → main screen, details → submenu, confirmation → cancel, Notifications → previous screen.
- Commands run in the background (separate FreeRTOS task), so there are no "Sending..." screens. The submenu status row shows live state and short inline results (for example `OK`, `WOL отправлен`, `Нет BLE связи`); router status refreshes in real time.
- Destructive actions ask for confirmation: short **OK** = yes, hold **OK** = no.

Main menu sections:

- **OpenWrt**: live Tailscale/Steer/CPU/RAM status row; «Детали», «Steer вкл/выкл», «Перезагр. роутер» (confirm).
- **ПК (Windows)**: live PC host/status row; shutdown/reboot (confirm), sleep, lock, play/pause, next, prev, volume +/-, Wake-on-LAN.
- **iPhone (BLE)**: live BLE/ANCS status row; play/pause, next, prev, camera shutter, volume down, mute.
- **Уведомления**: list of LAN/PC and iPhone notifications; UP/DOWN browse, short OK or hold OK exits. A new notification opens automatically for 8 seconds on the main screen.
- **Система**: «Детали», «Выключить», «Сброс Wi-Fi» (confirm).
- **Выключение**: «Система» → «Выключить» (short **OK** = yes, hold **OK** = no). The board shows `Выключение` / `Кнопка - вкл` and goes into deep sleep. Press any button (UP, DOWN or OK) to wake it: it reboots and starts as usual. Deep sleep does not cut power, so the charger and the LDO still draw a small current from the cell; for a real power cut use a soft-latch MOSFET (see below).

Details screen: UP/DOWN scroll, short OK or hold OK returns.

## Build and flash

PlatformIO, board `esp32-s3-devkitc-1`, port COM12. BLE HID uses `HijelHID_BLEKeyboard` and `NimBLE-Arduino`; the app partition is set by the custom `partitions.csv` (2.9 MB app). `fix_link_order.py` (`extra_scripts`) makes PlatformIO link NimBLE-Arduino's full host stack before the core's `libbt`, so BLE HID does not crash during GATT setup.

```
pio run
pio run -t upload
```

## Windows tools

- `ESP32RemoteSetup.exe` — single-file installer/uninstaller for the PC agent and the router CGI scripts (install or remove, PC and/or OpenWrt). It carries `pc_agent.py`, `pc_notify.py` and the `router/` scripts inside.
  Rebuild after changing the agent or the router scripts (PyInstaller, Python 3.8+):
  ```
  python -m pip install pyinstaller
  python -m PyInstaller ESP32RemoteSetup.spec --noconfirm
  ```
  The new `EXE` appears in `dist/ESP32RemoteSetup.exe`.
- PC GPU temperature works on NVIDIA (NVML from the driver, `nvml.dll`) and AMD (ADL, `atiadlxx.dll`). On a PC without either one the screen shows `--`.
- `setup_router.exe` — installs the CGI scripts on the router.
- `remove_router.exe` — removes the CGI scripts from the router.
- `pc_agent.py` — PC agent for LAN commands and notification forwarding.
- `pc_notify.py` — sends one notification to the device.

## License

MIT