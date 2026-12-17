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
hover() { xdotool mousemove --window "$bar" "$1" 16; }
width() {
    xwininfo -id "$bar" -shape | awk '/Window shape extents:/ { split($4, n, "x"); print n[1] }'
}
width_is() { [ "$(width)" = "$1" ]; }
title_visible() { measured=$(width); [ "${measured:-0}" -gt 0 ] && [ "$measured" -lt 300 ]; }
focused() { "$control" query windows | grep -F "win $(cat "$1") " | grep -F 'focused=1'; }

cat > "$dir/config.ini" <<'EOF'
[layout]
focusfollowsmouse = false
warpcursor = false
[bar]
barmargin = 0
segments = title | |
[theme]
dpi = 96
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
"$dir/client" 'Window title' >"$dir/first" &
first_pid=$!
eventually focused "$dir/first"
bar=$(xdotool search --onlyvisible --classname '^mwm$')
eventually title_visible
base=$(width)

"$control" win toggle float
hover 40
eventually window 'Floating window'
single=$(width)
[ "$single" -gt "$base" ]

# The pointer stays in place while the sticky icon takes the first slot.
"$control" win toggle sticky
eventually window 'Sticky across tags'
eventually width_is "$((2*single-base))"
hover 59
eventually window 'Floating window'
"$control" win toggle float
eventually no_tooltip
eventually width_is "$single"
hover 40
eventually window 'Sticky across tags'

# Identical titles still have independent indicators.
"$dir/client" 'Window title' >"$dir/second" &
second_pid=$!
eventually focused "$dir/second"
eventually no_tooltip
eventually width_is "$base"
"$control" focus next
eventually focused "$dir/first"
eventually window 'Sticky across tags'

xdotool click 1
eventually window 'mwm command palette'
eventually no_tooltip
xdotool key Escape
eventually closed 'mwm command palette'
"$control" win toggle sticky
eventually width_is "$base"
eventually no_tooltip

"$control" layout float
eventually width_is "$base"
"$control" win toggle full
eventually width_is "$base"
"$control" win toggle full

if grep -F 'CUI frame failed' "$dir/wm.log"; then exit 1; fi
printf 'Window title indicators and tooltips passed.\n'
