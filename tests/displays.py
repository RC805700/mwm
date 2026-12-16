"""Test the Displays applet against the Undocked CLI contract on a private X server."""

import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import time


def fake_undocked(root, args):
    setup = json.loads((root / "setup").read_text())
    current = root / "pending"
    if args == ["status", "--json"]:
        current.touch(exist_ok=True)
        pending = current.read_text()
        outputs = [
            dict(internal=i == 0, enabled=i == 0 or pending == "mirror", position=[0 if pending == "mirror" else 800*i, 0],
                 rotation=0, mode=dict(width=800, height=600), modes=[dict(width=800, height=600)])
            for i in range(setup)
        ]
        print(json.dumps(dict(version=1, confirmation_seconds=15 if pending else 0, outputs=outputs)))
    elif args == ["presets", "--json"]:
        print(json.dumps(dict(version=1, presets=[
            dict(name="Unavailable", matches=False), dict(name='Office "dock"', matches=True)
        ])))
    else:
        with (root / "actions").open("a") as log:
            print(json.dumps(args), file=log)
        if args and args[0] in ("layout", "preset"):
            current.write_text(args[1])
        if args in (["keep"], ["revert"]):
            current.write_text("")


def fake_ddcutil(root, args):
    monitors = json.loads((root / "ddc-monitors").read_text())
    if args[-1] == "detect":
        for number, (bus, connector, model, _) in enumerate(monitors, 1):
            print(f"Display {number}\n   I2C bus: /dev/i2c-{bus}\n   DRM connector: card1-{connector}"
                  f"\n   Monitor: DEL:{model}:serial-{bus}\n")
        return
    bus = int(args[args.index("--bus") + 1])
    monitor = next((monitor for monitor in monitors if monitor[0] == bus), None)
    assert monitor and args[args.index("--sn") + 1] == f"serial-{bus}", args
    level = root / f"ddc-level-{bus}"
    maximum = monitor[3]
    with (root / "ddc-actions").open("a") as log:
        if "getvcp" in args:
            print(json.dumps(["read", bus]), file=log)
            assert args[-1] == "10", args
            if maximum:
                print(f"VCP 10 C {level.read_text() if level.exists() else maximum*3//5} {maximum}")
            else:
                print("VCP 10 ERR")
        else:
            assert "--verify" in args and args[-3:-1] == ["setvcp", "10"], args
            target = int(args[-1])
            assert 0 <= target <= maximum, args
            if (root / "ddc-reject-write").exists():
                sys.exit(1)
            level.write_text(str(target))
            print(json.dumps(["write", bus, target]), file=log)


def run(*args):
    return subprocess.run(args, capture_output=True, text=True, timeout=5)


def checked(*args):
    result = run(*args)
    assert result.returncode == 0, (args, result.stdout, result.stderr)
    return result.stdout.strip()


def wait(fn):
    for _ in range(100):
        result = fn()
        if result:
            return result
        time.sleep(.06)
    raise AssertionError(f"Timed out waiting for {fn!r}")


def window(title):
    return run("xdotool", "search", "--onlyvisible", "--name", f"^{title}$").stdout.strip()


def key(*keys):
    checked("xdotool", "key", "--clearmodifiers", *keys)


def exercise(root, wm, control, tray):
    config = root / "config.ini"
    helpers = root / "bin"
    helpers.mkdir()
    command = root / "test undocked"
    python = shlex.quote(sys.executable)
    command.write_text(f'#!/bin/sh\nexec {python} "$MWM_DISPLAYS_TEST" --fixture "$@"\n')
    command.chmod(0o755)
    os.environ.update(MWM_DISPLAYS_TEST=str(Path(__file__).resolve()), MWM_DISPLAYS_TMP=str(root),
                      G_DEBUG="fatal-warnings")
    setup = root / "setup"
    setup.write_text("1")
    log = root / "actions"

    def configure(settings=""):
        config.write_text("[motion]\nreduced_motion = true\n[controls]\nbacklight_device = mwm-test-no-backlight\n"
                          f"[applets]\nundocked_command = {command}\n{settings}")

    def actions():
        return [json.loads(line) for line in log.read_text().splitlines()] if log.exists() else []

    def sent(*args):
        try:
            wait(lambda: list(args) in actions())
        except AssertionError as error:
            raise AssertionError(f"Expected {args!r} in {actions()!r}") from error

    def panel_height():
        found = window("mwm Displays")
        if not found:
            return 0
        geometry = checked("xdotool", "getwindowgeometry", "--shell", found)
        return int(next(line.removeprefix("HEIGHT=") for line in geometry.splitlines() if line.startswith("HEIGHT=")))

    def open_panel():
        def click_icon():
            if visible := window("mwm Displays"):
                return visible
            if icon := window("Displays"):
                run("xdotool", "mousemove", "--window", icon, "8", "8", "click", "1")
            return False

        wait(click_icon)
        time.sleep(.35)

    configure()
    wm_proc = subprocess.Popen([wm, "-c", config])
    tray_proc = None
    try:
        wait(lambda: run(control, "version").returncode == 0)
        tray_proc = subprocess.Popen([tray, "-c", config, "displays"], env=dict(os.environ, PATH=str(helpers)))
        wait((root / "pending").exists)
        time.sleep(.3)
        assert not window("Displays")

        setup.write_text("3")
        open_panel()
        full_height = wait(lambda: (height := panel_height()) > 300 and height)
        key("i")
        sent("identify")
        time.sleep(.35)
        key("m")
        sent("layout", "mirror")
        wait(lambda: 0 < panel_height() < full_height)
        key("r")
        sent("revert")
        wait(lambda: panel_height() == full_height)
        key("Down", "Down", "Down", "Return")
        sent("layout", "y")
        wait(lambda: 0 < panel_height() < full_height)
        key("k")
        sent("keep")
        wait(lambda: panel_height() == full_height)
        key("Escape")
        wait(lambda: not window("mwm Displays"))
        open_panel()
        wait(lambda: panel_height() == full_height)
        key("Down", "Down", "Down", "Down", "Return")
        sent("preset", 'Office "dock"')
        wait(lambda: 0 < panel_height() < full_height)
        key("o")
        sent()
        wait(lambda: not window("mwm Displays"))

        (root / "pending").write_text("")
        setup.write_text("1")
        wait(lambda: not window("Displays"))
        setup.write_text("3")
        configure("display_visibility = never\n")
        checked(control, "reload")
        time.sleep(.5)
        assert not window("Displays")

        setup.write_text("1")
        configure("display_visibility = always\ndisplay_identify = false\ndisplay_saved_presets = false\n")
        checked(control, "reload")
        open_panel()
        count = len(actions())
        key("i", "Down", "Return")
        time.sleep(.3)
        assert len(actions()) == count
        key("Escape")
        wait(lambda: not window("mwm Displays"))

        setup.write_text("3")
        configure("display_quick_presets = column\ndisplay_saved_presets = false\ndisplay_mirror = false\n")
        checked(control, "reload")
        open_panel()
        base_height = wait(lambda: (height := panel_height()) > 200 and height)
        key("Down", "Return")
        sent("layout", "column")
        assert tray_proc.poll() is None

        confirm_height = wait(lambda: 0 < (height := panel_height()) < base_height and height)
        row_height = base_height-confirm_height
        (root / "pending").write_text("")
        wait(lambda: panel_height() == base_height)
        monitors = root / "ddc-monitors"
        hdmi = [3, "HDMI-A-1", "Office LCD", 100]
        unsupported = [4, "DP-0", "Fixed brightness", 0]
        dp = [7, "DP-1", "Desk LCD", 200]
        internal = [11, "eDP-1", "Laptop", 100]
        monitors.write_text(json.dumps([hdmi, unsupported, dp, internal]))
        ddcutil = helpers / "ddcutil"
        ddcutil.write_text(f'#!/bin/sh\nexec {python} "$MWM_DISPLAYS_TEST" --ddc-fixture "$@"\n')
        ddcutil.chmod(0o755)
        checked(control, "reload")
        log_ddc = root / "ddc-actions"

        def ddc_actions():
            return [json.loads(line) for line in log_ddc.read_text().splitlines()] if log_ddc.exists() else []

        def wheel(button):
            checked("xdotool", "keydown", "Alt_L", "click", str(button), "keyup", "Alt_L")

        wait(lambda: all(["read", bus] in ddc_actions() for bus in (3, 4, 7)))
        sliders_height = base_height+2*row_height
        wait(lambda: panel_height() == sliders_height)
        assert ["read", 11] not in ddc_actions()
        key("Escape")
        wait(lambda: not window("mwm Displays"))
        checked("xdotool", "mousemove", "320", "400")
        wheel(4)
        wait(lambda: ["write", 7, 130] in ddc_actions())

        open_panel()
        wheel(5)
        wait(lambda: ["write", 7, 120] in ddc_actions())
        panel_id = window("mwm Displays")
        # Drag the second external slider, then release at a different position.
        second_track = sliders_height-65-row_height-12
        checked("xdotool", "mousemove", "--window", panel_id, "105", str(second_track), "mousedown", "1",
                "mousemove", "--window", panel_id, "210", str(second_track), "mouseup", "1")
        wait(lambda: any(action[:2] == ["write", 3] for action in ddc_actions()))

        # Simulate disconnecting the first monitor and reopening to rescan.
        monitors.write_text(json.dumps([hdmi, unsupported, internal]))
        key("Escape")
        wait(lambda: not window("mwm Displays"))
        open_panel()
        single_height = wait(lambda: base_height < (height := panel_height()) < sliders_height and height)
        last = len(ddc_actions())
        wheel(4)
        wait(lambda: any(action[:2] == ["write", 3] for action in ddc_actions()[last:]))

        # A monitor that rejects verified writes is removed from the controls.
        (root / "ddc-reject-write").touch()
        wheel(4)
        wait(lambda: 0 < panel_height() < single_height)
    finally:
        for proc in (tray_proc, wm_proc):
            if proc and proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=5)


if sys.argv[1:2] == ["--fixture"]:
    fake_undocked(Path(os.environ["MWM_DISPLAYS_TMP"]), sys.argv[2:])
elif sys.argv[1:2] == ["--ddc-fixture"]:
    fake_ddcutil(Path(os.environ["MWM_DISPLAYS_TMP"]), sys.argv[2:])
else:
    with tempfile.TemporaryDirectory(prefix="mwm-displays-test-") as directory:
        programs = sys.argv[1:] or ["./mwm", "./mwmc", "./mwm-tray"]
        exercise(Path(directory), *[Path(program).resolve() for program in programs])
