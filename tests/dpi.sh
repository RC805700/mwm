#!/bin/sh
# Run on a private X server and bus with a 3840x2160 screen.
set -eu

wm=${1:-./mwm}
control=${2:-./mwmc}
tray=${3:-./mwm-tray}
dir=$(mktemp -d)
cleanup() {
    status=$?
    for pid in ${applet_pid:-} ${client_pid:-} ${wm_pid:-}; do
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    done
    if [ "$status" -ne 0 ]; then cat "$dir"/*.log >&2; fi
    rm -rf "$dir"
}
trap cleanup EXIT

eventually() {
    tries=0
    until "$@" >/dev/null 2>&1; do
        tries=$((tries+1))
        [ "$tries" -lt 80 ] || { printf 'Timed out: %s\n' "$*" >&2; return 1; }
        sleep .1
    done
}

window() { xdotool search --onlyvisible --name "^$1$"; }
closed() { ! window "$1"; }
bar() { xdotool search --onlyvisible --classname '^mwm$'; }
size() { xwininfo -id "$1" | awk -v field="$2:" '{ sub(/^ +/, ""); if (index($0, field) == 1) print $NF }'; }
left() { xwininfo -id "$1" | awk '/Absolute upper-left X:/ { print $NF }'; }
click() { xdotool mousemove --window "$1" "$2" "$3" click 1; }
resources() { xprop -root -f RESOURCE_MANAGER 8s -set RESOURCE_MANAGER "$1"; }

cat > "$dir/config.ini" <<'EOF'
[layout]
borderpx = 5
gappx = 10
warpcursor = false
roundcorners = true
[bar]
segments = tags | cpu | datetime, tray
[system]
cpu_width = 200
tooltip_delay = 0
[motion]
reduced_motion = true
shadows = false
EOF
cp "$dir/config.ini" "$dir/base.ini"
cp "$wm" "$dir/mwm"
${CC:-cc} -o "$dir/client" tests/restart-client.c -lX11
"$dir/mwm" -c "$dir/config.ini" >"$dir/wm.log" 2>&1 &
wm_pid=$!
eventually "$control" version
"$dir/client" 'DPI test client' >"$dir/client.log" 2>&1 &
client_pid=$!
"$tray" -c "$dir/config.ini" notifications >"$dir/tray.log" 2>&1 &
applet_pid=$!
eventually window 'DPI test client'
eventually window Notifications
client_id=$(window 'DPI test client')
icon_id=$(window Notifications)

geometry() {
    [ "$(size "$(bar)" Height)" -eq "$1" ] &&
        [ "$(size "$icon_id" Height)" -eq "$2" ] &&
        [ "$(size "$client_id" 'Border width')" -eq "$3" ] &&
        [ "$(left "$client_id")" -eq "$4" ]
}

palette_width() {
    "$control" palette
    eventually window 'mwm command palette'
    [ "$(size "$(window 'mwm command palette')" Width)" -eq "$1" ]
    xdotool key Escape
    eventually closed 'mwm command palette'
}

eventually geometry 32 20 5 10
palette_width 530
click "$icon_id" 10 10
eventually window 'mwm Notifications'
applet_id=$(window 'mwm Notifications')
[ "$(size "$applet_id" Width)" -eq 386 ]

resources 'Xft.dpi: 192'
"$control" reload
eventually geometry 64 40 10 20
applet_scaled() { [ "$(size "$applet_id" Width)" -eq 772 ]; }
eventually applet_scaled
xdotool key Escape
eventually closed 'mwm Notifications'
palette_width 1060

# The tray, clock, and calendar remain clickable at 200%.
click "$icon_id" 20 20
eventually window 'mwm Notifications'
xdotool key Escape
eventually closed 'mwm Notifications'
tray_x=$(left "$icon_id")
xdotool mousemove "$((tray_x-106))" 42 click 1
eventually window 'mwm clock'
clock_id=$(window 'mwm clock')
[ "$(size "$clock_id" Width)" -eq 896 ]
shape_height() { xwininfo -id "$1" -shape | awk '/Window shape extents:/ { split($4, n, /[x+]/); print n[2] }'; }
collapsed=$(shape_height "$clock_id")
click "$clock_id" 85 "$((collapsed-37))"
timer_expanded() { [ "$(shape_height "$clock_id")" -gt "$collapsed" ]; }
eventually timer_expanded
xdotool key Escape
eventually closed 'mwm clock'
xdotool mousemove "$((tray_x-265))" 42 click 1
eventually window 'mwm calendar'
[ "$(size "$(window 'mwm calendar')" Width)" -eq 788 ]
xdotool key Escape
eventually closed 'mwm calendar'
xdotool mousemove 1920 42
eventually window 'mwm system tooltip'

# An explicit mwm DPI has priority, and the runtime gap is in reference pixels.
"$control" gap 12
printf '\n[theme]\ndpi = 144\n' >> "$dir/config.ini"
"$control" reload
eventually geometry 48 30 8 18
palette_width 795
resources 'Xft.dpi: 192
mwm.dpi: 144.5'
"$control" reload
palette_width 798
"$control" restart
palette_width 798
[ "$(window Notifications)" = "$icon_id" ]
resources 'Xft.dpi: 192
mwm.dpi: invalid'
if "$control" reload; then exit 1; fi
palette_width 798
resources 'Xft.dpi: 192
mwm.dpi: auto'
"$control" reload
palette_width 1060

cp "$dir/base.ini" "$dir/config.ini"
xprop -root -remove RESOURCE_MANAGER
"$control" reload
eventually geometry 32 20 5 12
palette_width 530
if grep -F 'CUI frame failed' "$dir/wm.log" "$dir/tray.log"; then exit 1; fi
printf 'DPI scaling, resource precedence, live reload and hot restart passed.\n'
