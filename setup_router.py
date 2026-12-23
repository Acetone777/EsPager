#!/usr/bin/env python3
import getpass
import sys

import paramiko

STATUS_SCRIPT = r'''#!/bin/sh
echo "Content-Type: application/json"
echo ""
TS_OUT=$(tailscale status 2>/dev/null)
TS_TOTAL=$(printf '%s\n' "$TS_OUT" | wc -l)
TS_ONLINE=$(printf '%s\n' "$TS_OUT" | grep -v "offline" | wc -l)
STEER_JSON=$(steer diag 2>/dev/null)
STEER_WARN=$(echo "$STEER_JSON" | grep -o '"warn":[0-9]*' | head -1 | cut -d: -f2)
STEER_FAIL=$(echo "$STEER_JSON" | grep -o '"fail":[0-9]*' | head -1 | cut -d: -f2)
[ -z "$STEER_WARN" ] && STEER_WARN=0
[ -z "$STEER_FAIL" ] && STEER_FAIL=0
CLIENTS=$(cat /tmp/dhcp.leases 2>/dev/null | wc -l)

W_IF=${W_IF:-}
V_IF=${V_IF:-}
for pair in $(echo "$QUERY_STRING" | tr '&' ' '); do
  key=$(echo "$pair" | cut -d= -f1)
  val=$(echo "$pair" | cut -d= -f2)
  case "$key" in
    wif) [ -n "$val" ] && W_IF="$val" ;;
    vif) [ -n "$val" ] && V_IF="$val" ;;
  esac
done
if [ -z "$W_IF" ]; then
  for d in /sys/class/net/*; do
    n=$(basename "$d")
    case "$n" in *warp*|*Warp*|*WARP*) W_IF="$n"; break ;; esac
  done
fi
if [ -z "$V_IF" ]; then
  for d in /sys/class/net/*; do
    n=$(basename "$d")
    case "$n" in *vpn*|*Vpn*|*VPN*) V_IF="$n"; break ;; esac
  done
fi
[ -z "$W_IF" ] && W_IF="zmwarp"
[ -z "$V_IF" ] && V_IF="zm_vpn2"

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

LOAD=$(cut -d' ' -f1 /proc/loadavg 2>/dev/null)
MEM_TOTAL=$(grep MemTotal /proc/meminfo 2>/dev/null | awk '{print $2}')
MEM_FREE=$(grep MemAvailable /proc/meminfo 2>/dev/null | awk '{print $2}')
CORES=$(nproc 2>/dev/null)
[ -z "$CORES" ] && CORES=$(grep -c '^processor' /proc/cpuinfo 2>/dev/null)
[ -z "$CORES" ] || [ "$CORES" = "0" ] && CORES=1
CPU_PCT=$(awk -v l="$LOAD" -v c="$CORES" 'BEGIN{p=l/c*100; if(p>100)p=100; if(p<0)p=0; printf "%.0f", p}')
MEM_PCT=0
if [ -n "$MEM_TOTAL" ] && [ "$MEM_TOTAL" -gt 0 ] 2>/dev/null; then
  MEM_PCT=$(awk -v t="$MEM_TOTAL" -v f="$MEM_FREE" 'BEGIN{printf "%.0f", (t-f)/t*100}')
fi
UPTIME=$(cut -d' ' -f1 /proc/uptime 2>/dev/null)
WAN_IP=$(ip -4 addr show 2>/dev/null | grep -o 'inet [0-9.]*' | grep -v '127\.' | head -1 | cut -d' ' -f2)
IFACES=$(ls /sys/class/net 2>/dev/null | tr '\n' ',' | sed 's/,$//')

cat <<EOF
{"ts_total":$TS_TOTAL,"ts_online":$TS_ONLINE,"steer_warn":$STEER_WARN,"steer_fail":$STEER_FAIL,"clients":$CLIENTS,"steer_stopped":$STEER_STOPPED,"warp_if":"$W_IF","warp_up":$W_UP,"warp_rx":$W_RX_SPD,"warp_tx":$W_TX_SPD,"warp_ip":"$W_IP","vpn_if":"$V_IF","vpn_up":$V_UP,"vpn_rx":$V_RX_SPD,"vpn_tx":$V_TX_SPD,"vpn_ip":"$V_IP","cpu_pct":$CPU_PCT,"mem_pct":$MEM_PCT,"uptime":"$UPTIME","wan_ip":"$WAN_IP","ifaces":"$IFACES"}
EOF
'''

ACTION_SCRIPT = r'''#!/bin/sh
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
'''


def ask(prompt, default=""):
    val = input(f"{prompt} [{default}]: ").strip()
    return val if val else default


def main():
    print("=== OpenWrt router setup ===")
    router = ask("Router IP", "192.168.1.1")
    user = ask("SSH user", "root")
    password = getpass.getpass("SSH password: ")

    print(f"Connecting to {user}@{router} ...")
    client = paramiko.SSHClient()
    client.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    client.connect(router, username=user, password=password, timeout=15)

    sftp = None
    try:
        sftp = client.open_sftp()
    except Exception:
        sftp = None

    for name, content in (("status.sh", STATUS_SCRIPT), ("action.sh", ACTION_SCRIPT)):
        remote = f"/www/cgi-bin/{name}"
        if sftp:
            with sftp.open(remote, "w") as f:
                f.write(content)
        else:
            stdin, stdout, stderr = client.exec_command(f"cat > {remote}")
            stdin.write(content)
            stdin.close()
            stdout.read()
        print(f"Uploaded {name}")

    if sftp:
        sftp.close()

    stdin, stdout, stderr = client.exec_command("chmod +x /www/cgi-bin/status.sh /www/cgi-bin/action.sh")
    stdout.read()
    err = stderr.read().decode(errors="replace")
    if err.strip():
        print("chmod warning:", err.strip())

    stdin, stdout, stderr = client.exec_command("ls -l /www/cgi-bin/status.sh /www/cgi-bin/action.sh")
    print(stdout.read().decode(errors="replace").strip())

    client.close()
    print("Done. Test: http://%s/cgi-bin/status.sh" % router)


if __name__ == "__main__":
    try:
        main()
    except Exception as e:
        print("ERROR:", e)
        sys.exit(1)