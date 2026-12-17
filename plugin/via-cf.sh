#!/bin/sh
# via-cf.sh — 一次过盾启动器
#   用法: via-cf.sh <url> [login.json]
# 分工: cfa11y.py 通过 AT-SPI 只在“真实存在且未勾选”的复选框上点一次；
#       via-lite-cf 的 C 插件负责 token 判定与 DOM 登录（CFCLICK_NO_CLICK=1 交出点击权）。
set -u
here=$(dirname "$0")
url=${1:?url}
login=${2:-}

export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-${HOME}/run}"
export DISPLAY=${DISPLAY:-:0}
unset GTK_A11Y
mkdir -p "$XDG_RUNTIME_DIR"; chmod 700 "$XDG_RUNTIME_DIR" 2>/dev/null

eval "$(dbus-launch --sh-syntax)"
export DBUS_SESSION_BUS_ADDRESS

pkill -u "$(id -u)" -x via-lite-cf 2>/dev/null || :
sleep 1

if [ -n "$login" ]; then
  set -- --software --private --auto-cf --auto-login "$login" "$url"
else
  set -- --software --private --auto-cf "$url"
fi
"$here/via-lite-cf" "$@" >${TMPDIR:-/tmp}/via-cf.log 2>&1 &
bpid=$!

# 等窗口出现
i=0
while [ $i -lt 40 ]; do
  i=$((i+1)); sleep 0.5
  w=$(xdotool search --onlyvisible --name 'Via Lite' 2>/dev/null | tail -n1) || w=""
  [ -n "$w" ] && break
done

if [ -f "$here/plugin/cfa11y.py" ]; then DRV="$here/plugin/cfa11y.py"; else DRV="$here/cfa11y.py"; fi
if [ "${USE_A11Y:-0}" = "1" ]; then python3 "$DRV" --timeout 75 --interval 1 --max-clicks 3 --settle 8; else
  echo "C-plugin mode (conservative clicks)"
  i=0
  while [ $i -lt 90 ]; do
    i=$((i+1)); sleep 1
    if grep -qa "finished: login done" ${TMPDIR:-/tmp}/via-cf.log 2>/dev/null; then echo "DONE=login"; break; fi
    w2=$(xdotool search --onlyvisible --name 'Via Lite' 2>/dev/null | tail -n1) || w2=""
    t=$(xdotool getwindowname "$w2" 2>/dev/null || echo "")
    case "$t" in
      *'Just a moment'*|*'Attention Required'*|*'请稍候'*|"") : ;;
      *) if [ $i -gt 6 ]; then echo "DONE=title:$t"; break; fi ;;
    esac
  done
fi
drv=$?

# 给登录留时间
sleep 6
w=$(xdotool search --onlyvisible --name 'Via Lite' 2>/dev/null | tail -n1) || w=""
echo "TITLE=$(xdotool getwindowname "$w" 2>/dev/null)"
echo "DRIVER_EXIT=$drv BROWSER_PID=$bpid"
exit $drv
