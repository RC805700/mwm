#!/bin/sh
# Run on a private X server, for example xvfb-run -a sh tests/audio.sh.
set -eu

wm=${1:-./mwm}
control=${2:-./mwmc}
dir=$(mktemp -d)
cleanup() {
    status=$?
    if [ -n "${pid:-}" ]; then
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    fi
    if [ "$status" -ne 0 ]; then
        cat "$dir/wm.log" "$dir/output" "$dir/input" >&2
    fi
    rm -rf "$dir"
}
trap cleanup EXIT

eventually() {
    tries=0
    until "$@" >/dev/null 2>&1; do
        tries=$((tries + 1))
        [ "$tries" -lt 80 ] || { printf 'Timed out: %s\n' "$*" >&2; return 1; }
        sleep .1
    done
}

cat > "$dir/config.ini" <<'EOF'
[bar]
segments = | volume |
[controls]
interval = 250
volume_step = 7
[motion]
reduced_motion = true
EOF
cat > "$dir/wpctl" <<'EOF'
#!/bin/sh
set -eu
dir=${0%/*}
command=$1
shift
if [ "$command" = set-volume ]; then
    [ "$1" = --limit ] && [ "$2" = 1.0 ] || exit 1
    shift 2
fi
[ "$1" = -- ] || exit 1
case "$2" in
    @DEFAULT_AUDIO_SINK@) device=output ;;
    @DEFAULT_AUDIO_SOURCE@) device=input ;;
    *) exit 1 ;;
esac
file=$dir/$device
if [ "$device" = input ] && [ -f "$dir/input-unavailable" ]; then
    touch "$dir/input-missing"
    exit 1
fi
read -r level muted < "$file"
case "$command" in
    get-volume)
        awk -v level="$level" -v muted="$muted" \
            'BEGIN { printf "Volume: %.2f%s\n", level/100, muted ? " [MUTED]" : "" }'
        touch "$dir/$device-read"
        exit 0 ;;
    set-volume) level=${3%%%} ;;
    set-mute) if [ "$3" = toggle ]; then muted=$((1-muted)); else muted=$3; fi ;;
    *) exit 1 ;;
esac
printf '%s %s\n' "$level" "$muted" > "$file.new"
mv "$file.new" "$file"
EOF
chmod +x "$dir/wpctl"
printf '40 0\n' > "$dir/output"
printf '60 0\n' > "$dir/input"
PATH="$dir:$PATH" "$wm" -c "$dir/config.ini" > "$dir/wm.log" 2>&1 &
pid=$!
eventually "$control" version
eventually test -f "$dir/output-read"
eventually test -f "$dir/input-read"
screen_width=$(xwininfo -root | awk '/Width:/ { print $2 }')
sound_icon() { xdotool mousemove "$((screen_width/2))" 21; }
alt_click() { xdotool keydown Alt_L click "$1" keyup Alt_L; }
panel() { xdotool search --onlyvisible --name '^Volume$'; }
audio_is() { grep -Fx "$1" "$dir/output" && grep -Fx "$2" "$dir/input"; }
expect_audio() { eventually audio_is "$@"; }

sound_icon
xdotool click 4
expect_audio '47 0' '60 0'
alt_click 4
expect_audio '47 0' '67 0'
alt_click 5
expect_audio '47 0' '60 0'
alt_click 3
expect_audio '47 0' '60 1'
xdotool click 3
expect_audio '47 1' '60 1'

xdotool click 1
eventually panel
id=$(panel)
height=$(xwininfo -id "$id" | awk '/Height:/ { print $2 }')
width=$(xwininfo -id "$id" | awk '/Width:/ { print $2 }')
click_row() { xdotool mousemove --window "$id" "$2" "$1" click "$3"; }
sleep .1
click_row 65 "$((width/2))" 1
expect_audio '50 0' '60 1'
xdotool mousemove --window "$id" "$((width/2))" "$((height/2+65))" mousedown 1 \
    mousemove --window "$id" "$((width-18))" "$((height/2+65))" mouseup 1
expect_audio '50 0' '100 1'
click_row "$((height/2+25))" "$((width/2))" 3
expect_audio '50 0' '100 0'
xdotool click 5
expect_audio '50 0' '93 0'
sound_icon
alt_click 3
expect_audio '50 0' '93 1'

touch "$dir/input-unavailable"
eventually test -f "$dir/input-missing"
sleep .1
alt_click 4
alt_click 3
sleep .25
audio_is '50 0' '93 1' >/dev/null
rm "$dir/input-unavailable" "$dir/input-read"
eventually test -f "$dir/input-read"
sleep .1
alt_click 3
expect_audio '50 0' '93 0'
printf 'Output and input sliders, mute, Alt gestures, and unavailable input passed.\n'
