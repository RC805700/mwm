#!/bin/sh
# Run on a private X server, for example xvfb-run -a sh tests/title-state.sh.
set -eu

wm=${1:-./mwm}
control=${2:-./mwmc}
dir=$(mktemp -d)
cleanup() {
    status=$?
    for pid in ${first_pid:-} ${second_pid:-} ${wm_pid:-}; do
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    done
    if [ "$status" -ne 0 ]; then cat "$dir/wm.log" >&2; fi
    rm -rf "$dir"
}
trap cleanup EXIT

eventually() {
    attempts=0
    until "$@" >/dev/null 2>&1; do
        attempts=$((attempts+1))
        [ "$attempts" -lt 40 ] || { printf 'Timed out: %s\n' "$*" >&2; return 1; }
        sleep .1
    done
}

window() { xdotool search --onlyvisible --name "^$1$"; }
closed() { ! window "$1"; }
no_tooltip() { ! xdotool search --onlyvisible --classname '^mwm-tooltip$'; }
hover() { xdotool mousemove --window "$bar" "$1" 24; }
width() {
    xwininfo -id "$bar" -shape | awk '/Window shape extents:/ { split($4, n, "x"); print n[1] }'
}
width_is() { [ "$(width)" = "$1" ]; }
title_visible() { measured=$(width); [ "${measured:-0}" -gt 0 ] && [ "$measured" -lt 300 ]; }
client_info() { "$control" query windows | grep -F "win $(cat "$1") "; }
focused() { client_info "$1" | grep -F 'focused=1'; }
flags() { client_info "$dir/first" | grep -F "float=$1 full=${3:-0} sticky=$2"; }

cat > "$dir/config.ini" <<'EOF'
[layout]
focusfollowsmouse = false
warpcursor = false
[bar]
barmargin = 0
segments = title | |
[theme]
dpi = 144
[system]
tooltip_delay = 0
[motion]
reduced_motion = true
shadows = false
EOF
${CC:-cc} -o "$dir/client" tests/restart-client.c -lX11
"$wm" -c "$dir/config.ini" >"$dir/wm.log" 2>&1 &
wm_pid=$!
eventually "$control" version
xdotool mousemove 400 400
"$dir/client" st >"$dir/first" &
first_pid=$!
eventually focused "$dir/first"
bar=$(xdotool search --onlyvisible --classname '^mwm$')
eventually title_visible
base=$(width)

"$control" win mode float
hover 24
eventually window 'Floating window'
# The 19px indicator at 150% DPI needs 29px so the full short title still fits.
single=$((base+29))
eventually width_is "$single"

# Sticky replaces the floating icon in the same slot.
"$control" win mode sticky
sticky_tip='Sticky across tags \(floating\)'
eventually window "$sticky_tip"
eventually width_is "$single"
hover 48
eventually no_tooltip
hover 24
eventually window "$sticky_tip"
"$control" win mode float
eventually flags 1 0
eventually window 'Floating window'
"$control" win mode float
eventually flags 0 0
eventually no_tooltip
eventually width_is "$base"

# The active mode survives a hot restart.
"$control" win mode sticky
eventually flags 1 1
eventually window "$sticky_tip"
"$control" win move 16 12
"$control" restart
eventually flags 1 1
bar=$(xdotool search --onlyvisible --classname '^mwm$')
xdotool mousemove 400 400
hover 24
eventually window "$sticky_tip"

# Identical titles still have independent indicators.
"$dir/client" st >"$dir/second" &
second_pid=$!
eventually focused "$dir/second"
eventually no_tooltip
eventually width_is "$base"
"$control" focus next
eventually focused "$dir/first"
eventually window "$sticky_tip"

"$control" win mode sticky
eventually flags 0 0
eventually width_is "$base"
eventually no_tooltip

# The plain title still opens the palette without a magnifying glass.
hover "$((base/2))"
xdotool click 1
eventually window 'mwm command palette'
eventually no_tooltip
xdotool key Escape
eventually closed 'mwm command palette'
"$control" win mode sticky
eventually flags 1 1
"$control" win mode normal
eventually flags 0 0
"$control" win mode normal
eventually flags 0 0
eventually width_is "$base"
eventually no_tooltip

"$control" layout float
eventually width_is "$base"
"$control" win toggle full
eventually width_is "$base"
"$control" win mode float
eventually flags 1 0 1
"$control" win toggle full
eventually flags 1 0
"$control" win mode normal
eventually flags 0 0

if grep -F 'CUI frame failed' "$dir/wm.log"; then exit 1; fi
printf 'Window title indicators and tooltips passed.\n'
