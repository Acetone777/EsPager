# ESP32-S3 + Nokia 1100 — OpenWrt status display

Small project: an ESP32-S3 SuperMini shows the status of an OpenWrt router on a Nokia 1100 LCD (PCF8814, 96×65). It reads data from the router over HTTP (CGI scripts) and shows Tailscale peers, Steer state, DHCP clients and Warp/VPN interfaces with live speed in MB/s. Three buttons provide a menu to view details and control Steer / reboot / reset Wi-Fi.

## Features

- Tailscale peers online/total, Steer warn/fail and on/off, DHCP client count.
- Warp and VPN (zmwarp / zm_vpn2) up/down status, IP and RX/TX speed in MB/s.
- Menu on 3 buttons: Details, Steer OFF, Steer ON, Reboot, Reset Wi-Fi, Back.
- AP mode with a web UI for first-time Wi-Fi setup (`http://192.168.4.1`), including Wi-Fi network scan.
- Reset Wi-Fi by holding UP+DOWN for 10 s (or 2 s at boot); only Wi-Fi config is cleared.
- Settings stored in NVS; survive reboots.
- Router IP and interface names are auto-detected; optional manual override in the web UI.
- Single-file Windows tool `setup_router.exe` to install the router CGI scripts over SSH.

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

Buttons (common to GND, INPUT_PULLUP):

| Button | GPIO |
|---|---|
| UP | 4 |
| DOWN | 5 |
| OK | 11 |

## Router setup (OpenWrt)

Copy `router/status.sh` and `router/action.sh` to `/www/cgi-bin/` on the router and make them executable, or use the Windows tool `setup_router.exe` (or `setup_router.ps1`).

- `status.sh` returns JSON status (Tailscale, Steer, clients, Warp/VPN).
- `action.sh?cmd=steer_off` turns Steer off.
- `action.sh?cmd=steer_on` turns Steer on.
- `action.sh?cmd=reboot` reboots the router.

Steer actions run in the background, so they do not block HTTP requests and do not interfere with zapret-manager/steer updates.

Interface names can be overridden with `W_IF` / `V_IF` environment variables (defaults `zmwarp` / `zm_vpn2`).

## First-time Wi-Fi setup

On first boot (or after reset) the device starts an access point:

- SSID: `ESP32-Setup`
- Password: `12345678`
- Open `http://192.168.4.1`, enter Wi-Fi SSID/password and router IP, press Save & Reboot.

Settings are stored in NVS.

## Reset Wi-Fi

Hold UP (GPIO4) and DOWN (GPIO5) for 10 seconds. Only the Wi-Fi config is cleared; the device reboots into AP mode. The same reset is available in the menu under "Reset WiFi" (with confirmation). Holding both buttons for 2 seconds during boot also resets.

## Build and flash

PlatformIO, board `esp32-s3-devkitc-1`, port COM12.

```
pio run
pio run -t upload
```

## Usage

- Main screen: Tailscale, Steer, clients, Warp/VPN with speed.
- OK on main screen opens the menu.
- In menu: UP/DOWN to select, OK to confirm.
  - Details — detailed view (scroll UP/DOWN, OK back).
  - Steer OFF — confirm turning Steer off.
  - Steer ON — confirm turning Steer on.
  - Reboot — confirm rebooting the router.
  - Reset WiFi — confirm clearing Wi-Fi config.
  - Back — return.

## Windows tools

- `setup_router.exe` — installs the CGI scripts on the router.
- `remove_router.exe` — removes the CGI scripts from the router.

## Windows setup tool

Run `setup_router.exe`, enter router IP, SSH user, password and interface names. It uploads and installs the CGI scripts. Source: `setup_router.py`.

## License

MIT