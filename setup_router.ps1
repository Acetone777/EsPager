# setup_router.ps1
# Single-file setup for OpenWrt router monitoring scripts.
# Usage:
#   powershell -ExecutionPolicy Bypass -File setup_router.ps1
#   powershell -ExecutionPolicy Bypass -File setup_router.ps1 -Router 192.168.2.1 -User root
# Requires: OpenSSH client (ssh, scp) available on Windows.

param(
    [string]$Router = "192.168.1.1",
    [string]$User = "root",
    [string]$WarpIf = "zmwarp",
    [string]$VpnIf = "zm_vpn2"
)

$ErrorActionPreference = "Stop"

function Test-Tool($name) {
    if (-not (Get-Command $name -ErrorAction SilentlyContinue)) {
        throw "Required tool '$name' not found. Install OpenSSH client."
    }
}

Test-Tool ssh
Test-Tool scp

$tmp = Join-Path $env:TEMP "router_setup_$(Get-Random)"
New-Item -ItemType Directory -Path $tmp | Out-Null

$statusPath = Join-Path $tmp "status.sh"
$actionPath = Join-Path $tmp "action.sh"

# ---- embedded status.sh ----
$statusContent = @'
#!/bin/sh
echo "Content-Type: application/json"
echo ""
# Tailscale peers
TS_OUT=$(tailscale status 2>/dev/null)
TS_TOTAL=$(printf '%s\n' "$TS_OUT" | wc -l)
TS_ONLINE=$(printf '%s\n' "$TS_OUT" | grep -v "offline" | wc -l)
# Steer diag
STEER_JSON=$(steer diag 2>/dev/null)
STEER_WARN=$(echo "$STEER_JSON" | grep -o '"warn":[0-9]*' | head -1 | cut -d: -f2)
STEER_FAIL=$(echo "$STEER_JSON" | grep -o '"fail":[0-9]*' | head -1 | cut -d: -f2)
[ -z "$STEER_WARN" ] && STEER_WARN=0
[ -z "$STEER_FAIL" ] && STEER_FAIL=0
# DHCP clients
CLIENTS=$(cat /tmp/dhcp.leases 2>/dev/null | wc -l)

# Interface names (overridable via env)
W_IF=${W_IF:-WARP_IF}
V_IF=${V_IF:-VPN_IF}
# parse query string (wif/vif) to allow override from device
for pair in $(echo "$QUERY_STRING" | tr '&' ' '); do
  key=$(echo "$pair" | cut -d= -f1)
  val=$(echo "$pair" | cut -d= -f2)
  case "$key" in
    wif) [ -n "$val" ] && W_IF="$val" ;;
    vif) [ -n "$val" ] && V_IF="$val" ;;
  esac
done

# Interface counters
NOW=$(date +%s)
W_RX=$(cat /sys/class/net/$W_IF/statistics/rx_bytes 2>/dev/null)
W_TX=$(cat /sys/class/net/$W_IF/statistics/tx_bytes 2>/dev/null)
V_RX=$(cat /sys/class/net/$V_IF/statistics/rx_bytes 2>/dev/null)
V_TX=$(cat /sys/class/net/$V_IF/statistics/tx_bytes 2>/dev/null)
[ -z "$W_RX" ] && W_RX=0
[ -z "$W_TX" ] && W_TX=0
[ -z "$V_RX" ] && V_RX=0
[ -z "$V_TX" ] && V_TX=0

PREV=/tmp/status_speed.prev
W_RX_SPD=0; W_TX_SPD=0; V_RX_SPD=0; V_TX_SPD=0
if [ -f "$PREV" ]; then
  read P_TS P_WRX P_WTX P_VRX P_VTX < "$PREV"
  DT=$((NOW - P_TS))
  if [ "$DT" -gt 0 ]; then
    W_RX_SPD=$(awk -v c="$W_RX" -v p="$P_WRX" -v d="$DT" 'BEGIN{printf "%.2f", (c-p)/1048576/d}')
    W_TX_SPD=$(awk -v c="$W_TX" -v p="$P_WTX" -v d="$DT" 'BEGIN{printf "%.2f", (c-p)/1048576/d}')
    V_RX_SPD=$(awk -v c="$V_RX" -v p="$P_VRX" -v d="$DT" 'BEGIN{printf "%.2f", (c-p)/1048576/d}')
    V_TX_SPD=$(awk -v c="$V_TX" -v p="$P_VTX" -v d="$DT" 'BEGIN{printf "%.2f", (c-p)/1048576/d}')
  fi
fi
for v in W_RX_SPD W_TX_SPD V_RX_SPD V_TX_SPD; do
  eval "val=\$$v"
  case "$val" in -*) eval "$v=0.0" ;; esac
done
echo "$NOW $W_RX $W_TX $V_RX $V_TX" > "$PREV"

if [ -f /etc/zm-steer/stopped ]; then STEER_STOPPED=1; else STEER_STOPPED=0; fi

W_UP=0; V_UP=0
[ "$(cat /sys/class/net/$W_IF/carrier 2>/dev/null)" = "1" ] && W_UP=1
[ "$(cat /sys/class/net/$V_IF/carrier 2>/dev/null)" = "1" ] && V_UP=1

W_IP=$(ip -4 addr show $W_IF 2>/dev/null | grep -o 'inet [0-9.]*' | head -1 | cut -d' ' -f2)
V_IP=$(ip -4 addr show $V_IF 2>/dev/null | grep -o 'inet [0-9.]*' | head -1 | cut -d' ' -f2)
[ -z "$W_IP" ] && W_IP=""
[ -z "$V_IP" ] && V_IP=""

printf '{"ts_total":%s,"ts_online":%s,"steer_warn":%s,"steer_fail":%s,"clients":%s,"steer_stopped":%s,"warp_up":%s,"warp_rx":%s,"warp_tx":%s,"warp_ip":"%s","vpn_up":%s,"vpn_rx":%s,"vpn_tx":%s,"vpn_ip":"%s"}\n' \
  "$TS_TOTAL" "$TS_ONLINE" "$STEER_WARN" "$STEER_FAIL" "$CLIENTS" "$STEER_STOPPED" \
  "$W_UP" "$W_RX_SPD" "$W_TX_SPD" "$W_IP" \
  "$V_UP" "$V_RX_SPD" "$V_TX_SPD" "$V_IP"
'@

# patch interface names
$statusContent = $statusContent -replace "WARP_IF", $WarpIf
$statusContent = $statusContent -replace "VPN_IF", $VpnIf

# ---- embedded action.sh ----
$actionContent = @'
#!/bin/sh
echo "Content-Type: application/json"
echo ""
CMD=$(echo "$QUERY_STRING" | tr '&' '\n' | grep '^cmd=' | head -1 | cut -d= -f2)
case "$CMD" in
  steer_off)
    ( /opt/zapret-manager-luci/backend.sh steer_action stop >/tmp/steer_off.log 2>&1 ) &
    echo '{"ok":true,"msg":"steer stopping"}'
    ;;
  steer_on)
    ( /opt/zapret-manager-luci/backend.sh steer_action apply >/tmp/steer_on.log 2>&1 ) &
    echo '{"ok":true,"msg":"steer starting"}'
    ;;
  reboot)
    (sleep 2; reboot) &
    echo '{"ok":true,"msg":"rebooting"}'
    ;;
  *)
    echo '{"ok":false,"msg":"unknown cmd"}'
    ;;
esac
'@

Set-Content -Path $statusPath -Value $statusContent -Encoding ASCII
Set-Content -Path $actionPath -Value $actionContent -Encoding ASCII

$target = "$User@$Router"

Write-Host ("Copying scripts to " + $target + ":/www/cgi-bin/ ...")
scp $statusPath "${target}:/www/cgi-bin/status.sh"
scp $actionPath "${target}:/www/cgi-bin/action.sh"

Write-Host "Setting permissions and (optionally) interface env..."
ssh $target "chmod +x /www/cgi-bin/status.sh /www/cgi-bin/action.sh; ls -l /www/cgi-bin/status.sh /www/cgi-bin/action.sh"

Write-Host "Done. Test: http://$Router/cgi-bin/status.sh"

Remove-Item -Recurse -Force $tmp