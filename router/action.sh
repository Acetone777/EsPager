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