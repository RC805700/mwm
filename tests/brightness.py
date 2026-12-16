"""Test the power segment's brightness popup on a private 1280×720 X server."""

import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import time


def fixture(root, args):
    if Path(sys.argv[0]).name == "wpctl":
        root.joinpath("audio").touch()
        if args[0] == "set-volume":
            with root.joinpath("audio").open("a") as log:
                print(*args[-2:], file=log)
        else:
            print("Volume: 0.40")
        return
    assert os.environ["LC_ALL"] == "C"
    monitors = json.loads(root.joinpath("monitors").read_text())
    if args[-1] == "detect":
        for n, (bus, connector, maximum) in enumerate(monitors, 1):
            print(f"Display {n}\n   I2C bus: /dev/i2c-{bus}\n   DRM connector: card1-{connector}"
                  f"\n   Monitor: DEL:Dell {bus}:serial-{bus}\n")
        return
    bus = int(args[args.index("--bus") + 1])
    maximum = next(m for b, c, m in monitors if b == bus)
    assert args[args.index("--sn") + 1] == f"serial-{bus}", args
    level = root / f"level-{bus}"
    if "getvcp" in args:
        assert args[-1] == "10", args
        value = level.read_text() if level.exists() else maximum*3//5
        with root.joinpath("reads").open("a") as log:
            print(bus, value, file=log)
        print(f"VCP 10 C {value} {maximum}" if maximum else "VCP 10 ERR")
        return
    assert "--verify" in args and args[-3:-1] == ["setvcp", "10"], args
    with root.joinpath("writes").open("a") as log:
        print(bus, args[-1], file=log)
    if (reject := root / "reject").exists():
        reject.unlink()
        sys.exit(1)
    level.write_text(args[-1])
    if (verify := root / "verify-fail").exists():
        verify.unlink()
        sys.exit(1)


def run(*args):
    return subprocess.run(args, capture_output=True, text=True, timeout=5)


def wait(fn, description):
    end = time.monotonic() + 13
    while time.monotonic() < end:
        if value := fn():
            return value
        time.sleep(.08)
    raise AssertionError(f"Timed out waiting for {description}")


def panel():
    return run("xdotool", "search", "--onlyvisible", "--name", "^Brightness$").stdout.strip()


def geometry():
    if not (window := panel()):
        return {}
    return dict(line.split("=") for line in run("xdotool", "getwindowgeometry", "--shell", window).stdout.splitlines())


def height():
    return int(geometry().get("HEIGHT", 0))


def xdo(*args):
    subprocess.run(["xdotool", *args], check=True, timeout=5)


def exercise(root, wm, control):
    helpers = root / "bin"
    helpers.mkdir()
    launcher = f'#!/bin/sh\nexec {shlex.quote(sys.executable)} {shlex.quote(str(Path(__file__).resolve()))} "$0" "$@"\n'
    for name in ("wpctl", "ddcutil"):
        helper = (helpers if name == "wpctl" else root) / name
        helper.write_text(launcher)
        helper.chmod(0o755)
    config = root / "config.ini"
    config.write_text("[bar]\nsegments = | volume, brightness |\n[motion]\nreduced_motion = true\n"
                      "[controls]\nbacklight_device = mwm-brightness-test-no-backlight\n")
    monitors = root / "monitors"
    monitors.write_text(json.dumps([[6, "HDMI-A-2", 200], [5, "DP-1", 100],
                                    [7, "DP-2", 0], [9, "eDP-1", 100]]))
    env = dict(os.environ, PATH=str(helpers), MWM_BRIGHTNESS_TEST=str(root))
    logs = root / "mwm.log"
    with logs.open("w") as output:
        proc = subprocess.Popen([wm, "-c", config], env=env, stdout=output, stderr=output)
    try:
        wait(lambda: run(control, "version").returncode == 0, "the window manager")
        wait(root.joinpath("audio").exists, "audio detection")

        def open_brightness():
            xdo("mousemove", "654", "21", "click", "1")
            wait(panel, "the bar brightness popup")

        def alt_click(button):
            xdo("keydown", "Alt_L", "click", str(button), "keyup", "Alt_L")

        writes = root / "writes"
        xdo("mousemove", "654", "21")
        alt_click(3)
        open_brightness()
        assert height() == 113, height()
        alt_click(4)
        assert not writes.exists()
        xdo("key", "Escape")
        root.joinpath("ddcutil").rename(helpers / "ddcutil")
        open_brightness()
        wait(lambda: height() == 113 + 2*92, "two supported external sliders")
        xdo("mousemove", "--window", panel(), "120", "45")
        alt_click(4)
        wait(lambda: writes.exists() and "5 65" in writes.read_text(), "Alt-scroll while the popup is open")
        xdo("key", "Escape")
        xdo("mousemove", "640", "450")
        alt_click(5)
        wait(lambda: "5 60" in writes.read_text(), "Alt-scroll with the popup closed")
        xdo("mousemove", "626", "21")
        xdo("click", "1")
        wait(lambda: run("xdotool", "search", "--onlyvisible", "--name", "^Volume$").stdout, "the sound icon")
        xdo("key", "Escape")
        alt_click(4)
        wait(lambda: "@DEFAULT_AUDIO_SOURCE@ 45%" in root.joinpath("audio").read_text(), "Alt-scroll on Sound")
        assert len(writes.read_text().splitlines()) == 2, writes.read_text()

        open_brightness()
        wait(lambda: height() == 113 + 2*92, "both external sliders")
        g = geometry()
        xdo("mousemove", "--window", g["WINDOW"], "80", "277", "mousedown", "1",
            "mousemove", "--window", g["WINDOW"], str(int(g["WIDTH"])-18), "277", "mouseup", "1")
        wait(lambda: "6 200" in writes.read_text(), "dragging the second external slider")

        reads = root / "reads"
        root.joinpath("verify-fail").touch()
        alt_click(5)
        wait(lambda: "5 55" in reads.read_text(), "reading back a write whose verification failed")
        assert height() == 113 + 2*92, height()

        previous_reads = reads.read_text().count("5 55\n")
        root.joinpath("reject").touch()
        alt_click(5)
        wait(lambda: "5 50" in writes.read_text() and reads.read_text().count("5 55\n") > previous_reads,
             "reading back the actual level after a rejected write")
        assert height() == 113 + 2*92, height()
        alt_click(5)
        wait(lambda: "5 50" in reads.read_text(), "adjusting brightness again after a failed write")
        assert writes.read_text().count("5 50\n") == 2, writes.read_text()

        alt_click(4)
        level = root / "level-5"
        wait(lambda: level.read_text() == "55", "setting a brightness other than 50 percent")
        xdo("key", "Escape")
        before_toggle = writes.read_text()
        xdo("mousemove", "640", "450")
        alt_click(3)
        xdo("mousemove", "654", "21", "click", "3")
        assert writes.read_text() == before_toggle, writes.read_text()
        alt_click(3)
        wait(lambda: level.read_text() == "0", "Alt-right-click dimming the first external monitor")
        run(control, "restart").check_returncode()
        open_brightness()
        wait(lambda: height() == 113 + 2*92, "both external sliders after a restart at zero brightness")
        xdo("mousemove", "654", "21")
        alt_click(3)
        wait(lambda: level.read_text() == "55", "Alt-right-click restoring the exact previous level after restart")
        assert writes.read_text()[len(before_toggle):] == "5 0\n5 55\n", writes.read_text()

        open_brightness()
        monitors.write_text("[]")
        wait(lambda: height() == 113, "disconnected monitors to disappear with the popup open")
        root.joinpath("level-8").write_text("0")
        monitors.write_text(json.dumps([[8, "DP-3", 201]]))
        xdo("key", "Escape")
        open_brightness()
        wait(lambda: height() == 113 + 92, "a newly attached monitor at zero brightness")
        xdo("mousemove", "654", "21")
        alt_click(3)
        wait(lambda: root.joinpath("level-8").read_text() == "101", "restoring to 50 percent with no prior level")
        print("Bar brightness sliders, optional ddcutil, write recovery, unplugging, and Alt-click gestures passed.")
    except Exception:
        print(logs.read_text(), file=sys.stderr)
        for name in ("reads", "writes", "audio"):
            if (path := root / name).exists():
                print(name, path.read_text(), file=sys.stderr)
        raise
    finally:
        proc.terminate()
        proc.wait(timeout=5)


if __name__ == "__main__":
    if "MWM_BRIGHTNESS_TEST" in os.environ:
        sys.argv.pop(0)
        fixture(Path(os.environ["MWM_BRIGHTNESS_TEST"]), sys.argv[1:])
    else:
        with tempfile.TemporaryDirectory(prefix="mwm-brightness-") as work:
            exercise(Path(work), *sys.argv[1:])
