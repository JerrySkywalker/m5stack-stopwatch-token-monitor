"""Local end-to-end test: synthetic authenticated Hub -> real relay -> shared UI."""

import argparse
import asyncio
import contextlib
import json
import os
from pathlib import Path
import socket
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.error import HTTPError
from urllib.request import Request, build_opener, ProxyHandler

from fixture_data import fixture
from watch_relay import Feed, SNAPSHOT_PATH, device_rows, hub_reader, serve, snapshot


DEVICE_ID_KEY = b"local-checks-device-order-fixture"


@contextlib.contextmanager
def running(server):
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        yield server
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)


def upstream(now):
    responses = fixture(now)

    class MockHub(BaseHTTPRequestHandler):
        available = True

        def log_message(self, *_):
            pass

        def do_GET(self):
            if self.headers.get("Authorization") != "Bearer fixture-hub":
                self.send_error(401)
                return
            if self.path not in responses:
                self.send_error(404)
                return
            if not type(self).available:
                self.send_error(503)
                return
            body = json.dumps(responses[self.path]).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    return ThreadingHTTPServer(("127.0.0.1", 0), MockHub), MockHub


def relay_checks():
    now = int(time.time())
    clock = [now]
    mock, handler = upstream(now)
    direct = build_opener(ProxyHandler({}))
    with running(mock):
        source = hub_reader(f"http://127.0.0.1:{mock.server_port}", "fixture-hub", allow_http=True)
        with running(serve(("127.0.0.1", 0), Feed(source, now=lambda: clock[0]), "fixture-watch")) as relay:
            base = f"http://127.0.0.1:{relay.server_port}"

            def get(path=SNAPSHOT_PATH, auth=True):
                headers = {"Authorization": "Bearer fixture-watch"} if auth else {}
                with direct.open(Request(base + path, headers=headers), timeout=3) as response:
                    return response.read().decode("ascii")

            def expect_error(status, path=SNAPSHOT_PATH, auth=True):
                try:
                    get(path, auth)
                except HTTPError as error:
                    assert error.code == status, error.code
                else:
                    raise AssertionError(f"Expected HTTP {status}")

            expect_error(401, auth=False)
            expect_error(404, "/api/stats")
            body = get()
            parsed = json.loads(body)
            assert parsed["today"]["tokens"] == 8_940_200
            assert parsed["month"]["cost"] == 136.11
            assert [row["label"] for row in parsed["tools"]] == ["codex", "claude", "hermes"]
            assert [row["pct"] for row in parsed["limits"]] == [76, 53, 18]
            assert len(parsed["trend"]) == 30 and parsed["trend"][-5]["tokens"] is None
            assert [row["stale"] for row in parsed["devices"]] == [False, True]
            assert "synthetic-private-host" not in body
            assert parsed["devices"][0]["label"] == "Device 1"
            assert len(body) < 8192

            handler.available = False
            assert get() == body  # Recent valid result is reused during the TTL.
            clock[0] += 31
            expect_error(502)
            handler.available = True
            recovered = get()
            assert json.loads(recovered)["asOf"] > parsed["asOf"]

        named_feed = Feed(source, now=lambda: clock[0], show_device_names=True, device_id_key=DEVICE_ID_KEY)
        with running(serve(("127.0.0.1", 0), named_feed, "fixture-watch")) as relay:
            req = Request(f"http://127.0.0.1:{relay.server_port}{SNAPSHOT_PATH}",
                          headers={"Authorization": "Bearer fixture-watch"})
            with direct.open(req, timeout=3) as response:
                named = json.load(response)["devices"]
            assert [row["label"] for row in named] == ["synthetic-private-host", "Device 2"]
            assert named[0]["named"] and "named" not in named[1]
            assert "id" not in parsed["devices"][0]
            keys = [row["id"] for row in named]
            stats = fixture(now)["/api/stats"]
            stats["devices"].reverse()
            assert [row["id"] for row in device_rows(stats, now, device_id_key=DEVICE_ID_KEY)] == keys[::-1]
            assert all(len(key) == 24 for key in keys) and len(set(keys)) == 2
            assert [row["id"] for row in device_rows(stats, now, device_id_key=b"other-key")] != keys[::-1]
        return body, recovered


def sim_status(sim):
    line = sim.console("tm status")
    assert line.startswith("@tm "), line
    return json.loads(line[4:])


def gadget_language(sim):
    reply = sim.console("get language")
    assert reply.startswith("@value "), reply
    return json.loads(reply[7:])["value"]


def swipe_left(sim):
    sim.touch(True, 373, 230)
    sim.run_for(0.08)
    sim.touch(True, 93, 230)
    sim.run_for(0.08)
    sim.touch(False)
    sim.run_for(0.08)


def tap_at(sim, x, y):
    sim.touch(True, x, y)
    sim.run_for(0.08)
    sim.touch(False)
    sim.run_for(0.08)


def menu_row(sim, row, *, personal=False):
    page = sim_status(sim)["page"]
    x = 234
    if page == "MainMenu":
        y = (165 if personal else 206) + row * 85
    elif page == "HermesMenu":
        y = 177 + row * 79
    elif page == "MonitorMenu":
        if 1 <= row <= 4:
            x = (143, 322)[(row - 1) % 2]
            y = 223 + (row - 1) // 2 * 68
        else:
            y = 157 if row == 0 else 356
    else:
        y = 152 + row * 52
    tap_at(sim, x, y)


def open_main_menu(sim):
    tap_at(sim, 111, 91)
    assert sim_status(sim)["page"] == "MainMenu"


def menu_battery_ui(body, output, mode, *, url="", token=""):
    from hermes_gadget.sim import Simulator

    sim = Simulator(url=url, token=token, board="sim-466x466-round")
    try:
        sim.start()
        assert sim.console(f"tm mode {mode}") == "@ok simulator mode"
        assert sim.wait_for(lambda: sim_status(sim)["visible"], timeout=12)
        assert sim.console("tm language zh") == "@ok Token Monitor"
        assert sim.console("tm inject " + body) == "@ok snapshot"
        open_main_menu(sim)
        states = (
            ("normal", 72, False, False, bytes((99, 219, 156))),
            ("low", 18, False, False, bytes((255, 125, 115))),
            ("charging", 84, True, True, bytes((115, 215, 255))),
            ("usb-idle", 72, True, False, bytes((99, 219, 156))),
        )
        original_menu = None
        for name, percent, usb, charging, color in states:
            sim.set_power({"battery_present": True, "battery_percent": percent,
                           "external_power": usb, "charging": charging})
            assert sim.wait_for(
                lambda: sim.status()["power"].get("battery_percent") == percent, timeout=7)
            # A plug-in notice may temporarily cover the menu while the USB cable connects.
            assert sim.wait_for(lambda: sim_status(sim)["visible"], timeout=7)
            sim.run_for(0.1)
            assert sim_status(sim)["page"] == "MainMenu"
            row = sim.rgb888(50, 51)
            fill_pixels = sum(row[i:i + 3] == color for i in range(160 * 3, 230 * 3, 3))
            assert fill_pixels == (38 * percent + 50) // 100, (mode, name, fill_pixels)
            menu = sim.rgb888(68)
            if original_menu is None:
                original_menu = menu
            assert menu == original_menu, (mode, name)
            if name != "usb-idle":
                sim.screenshot(output / f"battery-{mode}-{name}.png")
    finally:
        sim.close()


def standalone_menu(sim, output):
    tap_at(sim, 80, 92)
    assert sim_status(sim)["page"] == "MainMenu"
    tap_at(sim, 234, 249)  # Gap between the two large cards.
    tap_at(sim, 118, 403)  # Outside the return button.
    assert sim_status(sim)["page"] == "MainMenu"
    tap_at(sim, 70, 206)  # Inside the large card, near its left edge.
    assert sim_status(sim)["page"] == "MonitorMenu"
    sim.screenshot(output / "30-monitor-menu-en.png")
    tap_at(sim, 233, 223)  # Horizontal gap between page shortcuts.
    tap_at(sim, 143, 257)  # Vertical gap between page shortcuts.
    assert sim_status(sim)["page"] == "MonitorMenu"
    tap_at(sim, 108, 135)  # First action, below the header arrow.
    assert sim_status(sim)["page"] == "Overview"
    open_main_menu(sim)
    menu_row(sim, 0)
    tap_at(sim, 164, 414)
    assert sim_status(sim)["page"] == "MainMenu"
    tap_at(sim, 298, 415)
    assert sim_status(sim)["page"] == "Overview"
    tap_at(sim, 380, 92)  # Right edge of the larger gear button.
    assert sim_status(sim)["page"] == "Settings"
    tap_at(sim, 230, 403)
    assert sim_status(sim)["page"] == "Overview"
    for row, page in enumerate(("Overview", "Quotas", "Trend", "Devices"), start=1):
        open_main_menu(sim)
        if row == 1:
            sim.screenshot(output / "21-watch-main-menu-en.png")
            # The standalone menu has Device Settings in the second row, where the personal profile has Hermes.
            menu_row(sim, 1)
            assert sim_status(sim)["page"] == "DeviceSettings"
            sim.screenshot(output / "22-device-settings-en.png")
            menu_row(sim, 0)
            assert sim_status(sim)["language"] == gadget_language(sim) == "zh"
            sim.screenshot(output / "23-device-settings-zh.png")
            menu_row(sim, 0)
            assert sim_status(sim)["language"] == gadget_language(sim) == "en"
            menu_row(sim, 2)
            assert sim.wait_screen("settings", timeout=3) and not sim_status(sim)["visible"]
            sim.screenshot(output / "24-device-brightness.png")
            assert sim.console("settings close") == "@ok settings closed"
            assert sim_status(sim)["page"] == "DeviceSettings" and sim_status(sim)["visible"]
            menu_row(sim, 3)
            assert sim.wait_screen("settings", timeout=3) and not sim_status(sim)["visible"]
            sim.screenshot(output / "25-device-volume.png")
            assert sim.console("settings close") == "@ok settings closed"
            assert sim_status(sim)["page"] == "DeviceSettings"
            menu_row(sim, 4)
            assert sim_status(sim)["page"] == "Ambient"
            tap_at(sim, 230, 367)
            assert sim_status(sim)["page"] == "DeviceSettings"
            menu_row(sim, 1)
            assert sim_status(sim)["page"] == "DeviceSettings"  # Simulator offers USB configuration.
            tap_at(sim, 111, 91)
            assert sim_status(sim)["page"] == "MainMenu"
        menu_row(sim, 0)
        assert sim_status(sim)["page"] == "MonitorMenu"
        menu_row(sim, row)
        assert sim_status(sim)["page"] == page
    open_main_menu(sim)
    menu_row(sim, 0)
    menu_row(sim, 5)
    assert sim_status(sim)["page"] == "Settings"
    tap_at(sim, 230, 403)
    assert sim_status(sim)["page"] == "MonitorMenu"
    menu_row(sim, 1)
    assert sim_status(sim)["page"] == "Overview"


def quota_split(sim, output):
    now = int(time.time())
    data = fixture(now)
    stats = data["/api/stats"]
    stats["limits"]["providers"] = [{
        "provider": "opencode",
        "windows": [
            {"kind": "session", "windowMinutes": 300, "remainingPercent": 100},
            {"kind": "weekly", "windowMinutes": 10080, "remainingPercent": 70},
            {"kind": "billing", "windowMinutes": 43200, "remainingPercent": 85},
            {"kind": "other", "remainingPercent": 99},
        ],
    }, {
        "provider": "cursor",
        "windows": [{"kind": "session", "remainingPercent": 25}],
    }, {
        "provider": "gemini",
        "stale": True,
        "windows": [{"kind": "session", "remainingPercent": 1}],
    }]
    payload = snapshot(stats, data["/api/history"], now)
    assert [(row["period"], row["pct"]) for row in payload["limits"]] == [
        ("session", 100), ("week", 70), ("month", 85), ("unknown", 99), ("session", 25), ("session", 1),
    ]
    assert sim.console("tm inject " + json.dumps(payload, separators=(",", ":"))) == "@ok snapshot"
    assert sim_status(sim)["ring_provider"] == ""

    def select_provider(y, label):
        tap_at(sim, 350, 91)
        assert sim_status(sim)["page"] == "Settings"
        tap_at(sim, 290, 310)
        assert sim_status(sim)["page"] == "Ring"
        tap_at(sim, 210, y)
        assert sim_status(sim)["page"] == "Settings"
        assert sim_status(sim)["ring_provider"] == label
        tap_at(sim, 245, 403)
        assert sim_status(sim)["page"] == "Quotas"

    select_provider(179, "Cursor")
    sim.screenshot(output / "11-ring-short.png")
    tap_at(sim, 156, 132)
    state = sim_status(sim)
    assert state["quota_view"] == "short" and state["quota_count"] == 3
    # At 9 o'clock a 25% fill reaches the perimeter, but a stale 1% fill does not.
    offset = 11 * 3
    short_color = sim.rgb888(233, 234)[offset:offset + 3]
    assert short_color[2] > short_color[0] > short_color[1] > 100  # Cursor purple
    tap_at(sim, 300, 132)
    state = sim_status(sim)
    assert state["quota_view"] == "cycle" and state["quota_count"] == 2
    assert state["ring_provider"] == "Cursor" and max(sim.rgb888(233, 234)[offset:offset + 3]) < 100
    select_provider(257, "OpenCode")
    cycle_color = sim.rgb888(233, 234)[offset:offset + 3]
    assert cycle_color[0] > cycle_color[2] > cycle_color[1] > 100  # OpenCode pink
    sim.screenshot(output / "12-ring-cycle.png")
    select_provider(140, "")
    assert sim.rgb888(233, 234)[offset:offset + 3] == b"\0\0\0"
    select_provider(257, "OpenCode")
    assert sim.console("tm inject-error") == "@ok simulated relay failure"
    assert max(sim.rgb888(233, 234)[offset:offset + 3]) < 100  # Cached data leaves an empty track.
    for item in payload["limits"]:
        item.pop("period")
    payload.pop("limitsMore")
    assert sim.console("tm inject " + json.dumps(payload, separators=(",", ":"))) == "@ok snapshot"
    assert sim_status(sim)["quota_count"] == 2


def settings_ui(sim, output):
    swipe_left(sim)
    assert sim_status(sim)["page"] == "Quotas"
    assert sim_status(sim)["language"] == "en"
    assert sim_status(sim)["interval_seconds"] == 60
    tap_at(sim, 350, 91)
    assert sim_status(sim)["page"] == "Settings"
    english = sim.screenshot(output / "8-settings-en.png").read_bytes()
    tap_at(sim, 305, 150)
    assert sim_status(sim)["language"] == "zh"
    assert gadget_language(sim) == "zh"
    chinese = sim.screenshot(output / "9-settings-zh.png").read_bytes()
    assert chinese != english
    for interval in (120, 300, 900, 30, 60, 120):
        before = sim_status(sim)["refresh_requested"]
        tap_at(sim, 302, 220)
        state = sim_status(sim)
        assert state["interval_seconds"] == interval and state["refresh_requested"] == before + 1
    for invalid in ("0", "61", "4294967296", "60s"):
        assert sim.console(f"tm interval {invalid}").startswith("@error")
    assert sim_status(sim)["interval_seconds"] == 120
    tap_at(sim, 240, 403)
    assert sim_status(sim)["page"] == "Quotas"
    sim.screenshot(output / "10-quotas-zh.png")
    tap_at(sim, 350, 91)
    before = sim_status(sim)["refresh_requested"]
    tap_at(sim, 305, 255)
    assert sim_status(sim)["page"] == "Quotas" and sim_status(sim)["refresh_requested"] == before + 1


def same_ui(sim, body, recovered, output):
    assert sim.console("tm inject " + body) == "@ok snapshot"
    labels = ("Overview", "Quotas", "Trend", "Devices")
    frames = []
    for index, name in enumerate(labels, start=1):
        state = sim_status(sim)
        assert state["page"] == name and state["data"] and state["visible"], state
        image = sim.screenshot(output / f"{index}-{name.lower()}.png")
        frames.append(image.read_bytes())
        swipe_left(sim)
    assert len(set(frames)) == len(labels)
    assert sim_status(sim)["page"] == "Overview"

    assert sim.console("tm inject {broken}") == "@error invalid snapshot"
    state = sim_status(sim)
    assert state["data"] and state["visible"]
    stale = sim.screenshot(output / "5-cached.png").read_bytes()
    assert stale not in frames
    assert sim.console("tm inject-error") == "@ok simulated relay failure"
    assert sim_status(sim)["status"] == 503 and sim_status(sim)["data"]
    assert sim.console("tm inject " + recovered) == "@ok snapshot"
    assert sim_status(sim)["status"] == 200

    assert sim.console("tm endpoint http://192.168.1.2/watch/v1/snapshot").startswith("@error")
    assert sim.console("tm lab http://203.0.113.1/watch/v1/snapshot").startswith("@error")
    assert sim.console("tm lab http://192.168.1.2/watch/v1/snapshot") == "@ok Token Monitor"
    assert sim.console("tm token local-test").startswith("@error")
    assert sim.console("tm endpoint https://relay.example/watch/v1/snapshot") == "@ok Token Monitor"
    assert sim.console("tm token local-test") == "@ok Token Monitor"
    assert sim.console("tm endpoint https://other.example/watch/v1/snapshot").startswith("@error")
    assert "local-test" not in sim.console("tm status")


def advance(sim, seconds):
    # Use the simulator's monotonic clock so a firmware timeout does not slow the tests.
    sim._t0 -= seconds
    sim.step()


def ambient_ui(sim, body, output):
    data = json.loads(body)
    data["limits"] = [
        {"label": "OpenCode #1 5h", "pct": 100, "period": "session", "minutes": 300},
        {"label": "OpenCode #1 billing", "pct": 85, "period": "month", "minutes": 43200},
    ]
    assert sim.console("tm inject " + json.dumps(data, separators=(",", ":"))) == "@ok snapshot"
    state = sim_status(sim)
    assert state["ambient_mode"] == "off" and state["ambient_delay_seconds"] == 30
    assert state["ambient_duration_seconds"] == 0 and state["quota_view"] == "cycle"
    advance(sim, 40)
    assert sim_status(sim)["display_mode"] == "active"
    tap_at(sim, 350, 91)
    tap_at(sim, 270, 362)
    assert sim_status(sim)["page"] == "Ambient"
    tap_at(sim, 270, 150)
    assert sim_status(sim)["ambient_mode"] == "always"
    tap_at(sim, 270, 150)
    assert sim_status(sim)["ambient_mode"] == "usb"
    tap_at(sim, 270, 200)
    assert sim_status(sim)["ambient_delay_seconds"] == 60
    tap_at(sim, 270, 255)
    assert sim_status(sim)["ambient_duration_seconds"] == 15
    assert sim_status(sim)["power_led"] is True
    tap_at(sim, 270, 310)
    assert sim_status(sim)["power_led"] is False
    tap_at(sim, 270, 310)
    assert sim_status(sim)["power_led"] is True
    tap_at(sim, 270, 310)
    assert sim_status(sim)["power_led"] is False
    sim.screenshot(output / "18-ambient-settings-zh.png")
    tap_at(sim, 230, 367)
    assert sim_status(sim)["page"] == "Settings"
    tap_at(sim, 230, 403)
    assert sim_status(sim)["page"] == "Quotas"

    for cmd in ("ambient-delay 10", "ambient-duration 15"):
        assert sim.console("tm " + cmd) == "@ok Token Monitor"
    for cmd in ("ambient usb-only", "ambient-delay 0", "ambient-duration 16", "ambient-duration 4294967296"):
        assert sim.console("tm " + cmd).startswith("@error")
    assert sim.console("set charging_notice off") == "@ok charging_notice"
    sim.set_power({"external_power": True})
    advance(sim, 8)
    assert sim_status(sim)["display_mode"] == "active"
    page = sim.rgb888()
    advance(sim, 2)
    assert sim_status(sim)["display_mode"] == "ambient" and sim.peripherals.backlight == 10
    ambient = sim.rgb888()
    assert ambient != page
    sim.screenshot(output / "19-ambient-cycle-zh.png")
    assert sim.console("tm inject-error") == "@ok simulated relay failure"
    assert sim_status(sim)["display_mode"] == "ambient" and sim.rgb888() != ambient
    sim.screenshot(output / "20-ambient-cache-zh.png")
    assert sim.console("tm inject " + json.dumps(data, separators=(",", ":"))) == "@ok snapshot"
    assert sim_status(sim)["display_mode"] == "ambient"
    advance(sim, 14)
    assert sim_status(sim)["display_mode"] == "ambient"
    advance(sim, 1)
    assert sim_status(sim)["display_mode"] == "off" and sim.peripherals.backlight == 0
    tap_at(sim, 156, 132)
    state = sim_status(sim)
    assert state["display_mode"] == "active" and sim.peripherals.backlight > 10
    assert state["quota_view"] == "cycle" and state["page"] == "Quotas"

    assert sim.console("tm ambient-duration 0") == "@ok Token Monitor"
    advance(sim, 10)
    assert sim_status(sim)["display_mode"] == "ambient"
    sim.set_power({"external_power": False})
    advance(sim, 1)
    assert sim_status(sim)["display_mode"] == "off" and sim.peripherals.backlight == 0
    # With charging notices disabled, replugging restores the low-brightness face.
    sim.set_power({"external_power": True})
    advance(sim, 1)
    assert sim_status(sim)["display_mode"] == "ambient"
    tap_at(sim, 156, 132)
    assert sim_status(sim)["display_mode"] == "active" and sim_status(sim)["quota_view"] == "cycle"

    assert sim.console("tm ambient always") == "@ok Token Monitor"
    sim.set_power({"external_power": False})
    advance(sim, 10)
    assert sim_status(sim)["display_mode"] == "ambient" and sim.peripherals.backlight == 10
    advance(sim, 65)
    assert sim_status(sim)["display_mode"] == "ambient"
    assert sim.console("tm ambient usb") == "@ok Token Monitor"
    advance(sim, 10)
    assert sim_status(sim)["display_mode"] == "off" and sim.peripherals.backlight == 0


def ring_on_startup(body, output, mode):
    from hermes_gadget.sim import Simulator
    from tempfile import TemporaryDirectory

    initial = json.loads(body)
    monthly = {"label": "OpenCode #1 monthly", "period": "month", "pct": 85}
    hourly = {"label": "OpenCode #1 5h", "period": "session", "pct": 100}
    initial["limits"] = [monthly]
    initial.pop("limitsMore", None)
    with TemporaryDirectory(prefix="stopwatch-ring-startup-") as directory:
        state_dir = Path(directory)
        (state_dir / "nvs.json").write_text(json.dumps({"tm_ring_src": "OpenCode", "language": "zh"}), encoding="utf-8")
        for restart in (False, True):
            sim = Simulator(board="sim-466x466-round", state_dir=state_dir)
            try:
                sim.start()
                assert sim.console(f"tm mode {mode}") == "@ok simulator mode"
                assert sim.wait_for(lambda: sim_status(sim)["visible"], timeout=8)
                assert sim_status(sim)["page"] == "Overview"
                offset = 11 * 3
                assert max(sim.rgb888(233, 234)[offset:offset + 3]) < 100  # Waiting for the first snapshot.
                payload = {**initial, "limits": [hourly, monthly] if restart else [monthly]}
                assert sim.console("tm inject " + json.dumps(payload, separators=(",", ":"))) == "@ok snapshot"
                state = sim_status(sim)
                assert state["page"] == "Overview" and state["ring_provider"] == "OpenCode", state
                color = sim.rgb888(233, 234)[offset:offset + 3]
                assert color[0] > color[2] > color[1] > 100, (state, color)
                assert state["quota_view"] == "cycle", state
                name = "ring-restored-cycle" if restart else "ring-first-snapshot"
                sim.screenshot(output / f"{name}-{mode}.png")
                if not restart:
                    swipe_left(sim)
                    assert sim_status(sim)["page"] == "Quotas"
                    tap_at(sim, 156, 132)
                    assert sim_status(sim)["quota_view"] == "short"
                    assert max(sim.rgb888(233, 234)[offset:offset + 3]) < 100
                    tap_at(sim, 300, 132)
                    assert sim_status(sim)["quota_view"] == "cycle"
            finally:
                sim.close()


def phone_source_ui(relay_body, phone_body, output, mode):
    from hermes_gadget.sim import Simulator
    from tempfile import TemporaryDirectory

    with TemporaryDirectory(prefix="stopwatch-source-") as directory:
        state_dir = Path(directory)
        sim = Simulator(board="sim-466x466-round", state_dir=state_dir)
        try:
            sim.start()
            assert sim.console(f"tm mode {mode}") == "@ok simulator mode"
            assert sim.wait_for(lambda: sim_status(sim)["visible"], timeout=8)
            assert sim.console("tm language zh") == "@ok Token Monitor"
            assert sim.console("tm endpoint https://relay.example/watch/v1/snapshot") == "@ok Token Monitor"
            assert sim.console("tm token fixture-ble-test") == "@ok Token Monitor"
            assert sim.console("tm inject " + relay_body) == "@ok snapshot"
            assert sim_status(sim)["data_source"] == "relay"

            tap_at(sim, 350, 91)
            tap_at(sim, 145, 255)
            assert sim_status(sim)["page"] == "DataSource"
            tap_at(sim, 230, 204)
            state = sim_status(sim)
            assert state["data_source"] == "phone" and state["relay_state"] == "cached"
            assert not state["relay_poll_ready"]
            sim.screenshot(output / f"38-data-source-{mode}.png")
            tap_at(sim, 230, 258)
            assert '\"pairing\":true' in sim.console("phone")
            sim.screenshot(output / f"39-phone-pairing-{mode}.png")
            assert sim.console("phone pair close") == "@ok phone pairing closed"
            assert sim.console("tm back") == "@ok Token Monitor"

            assert sim.console("tm inject-phone " + phone_body) == "@error invalid phone snapshot"
            assert sim.console("tm phone-link up") == "@ok Token Monitor"
            assert sim.console("tm inject-phone " + phone_body) == "@ok snapshot"
            received = sim_status(sim)
            assert received["relay_state"] == "current" and received["phone_connected"]
            assert received["snapshot_as_of"] == json.loads(phone_body)["asOf"]
            sim.set_network(False)
            state = sim_status(sim)
            assert not state["wifi_online"] and state["relay_state"] == "current"
            assert state["refresh_requested"] == received["refresh_requested"]
            sim.screenshot(output / f"40-phone-without-wifi-{mode}.png")
            assert sim.console("tm inject " + relay_body) == "@error invalid snapshot"
            assert sim.console("tm inject-phone {invalid}") == "@error invalid phone snapshot"
            assert sim_status(sim)["snapshot_as_of"] == received["snapshot_as_of"]
            assert sim.console("tm inject-phone " + phone_body) == "@ok snapshot"
            assert sim.console("tm phone-link down") == "@ok Token Monitor"
            assert sim.console("tm phone-link up") == "@ok Token Monitor"
            assert sim_status(sim)["relay_state"] == "cached"
            assert sim.console("tm inject-phone " + phone_body) == "@ok snapshot"
            assert sim_status(sim)["relay_state"] == "current"
        finally:
            sim.close()

        sim = Simulator(board="sim-466x466-round", state_dir=state_dir)
        try:
            sim.start()
            assert sim.console(f"tm mode {mode}") == "@ok simulator mode"
            state = sim_status(sim)
            assert state["data_source"] == "phone" and state["relay_configured"] and state["authenticated"]
            assert not state["relay_poll_ready"]
            assert sim.console("tm source relay") == "@ok Token Monitor"
            sim.set_network(True)
            assert sim_status(sim)["relay_poll_ready"]
            assert sim.console("tm inject " + relay_body) == "@ok snapshot"
            assert sim_status(sim)["relay_state"] == "current"
        finally:
            sim.close()


def device_order_ui(output):
    from hermes_gadget.sim import Simulator
    from tempfile import TemporaryDirectory

    now = int(time.time())
    data = fixture(now)
    stats, history = data["/api/stats"], data["/api/history"]
    payload = snapshot(stats, history, now, device_id_key=DEVICE_ID_KEY, show_device_names=True)
    legacy = snapshot(stats, history, now, show_device_names=True)
    first = "tm endpoint https://order-a.example/watch/v1/snapshot"
    second = "tm endpoint https://order-b.example/watch/v1/snapshot"

    def inject(sim, body, phone=False):
        prefix = "tm inject-phone " if phone else "tm inject "
        assert sim.console(prefix + json.dumps(body)) == "@ok snapshot"

    def device_rows_pixels(sim):
        pixels = sim.rgb888()
        return pixels[120 * 466 * 3:351 * 466 * 3]

    def open_order(sim):
        tap_at(sim, 233, 372)
        assert sim_status(sim)["page"] == "DeviceOrder"

    with TemporaryDirectory(prefix="stopwatch-device-order-") as directory:
        state = Path(directory)
        sim = Simulator(board="sim-466x466-round", state_dir=state)
        try:
            sim.start()
            assert sim.console("tm mode watch") == "@ok simulator mode"
            assert sim.wait_for(lambda: sim_status(sim)["visible"], timeout=8)
            assert sim.console("tm language zh") == "@ok Token Monitor"
            assert sim.console(first) == "@ok Token Monitor"
            inject(sim, legacy)
            assert sim.console("tm previous") == "@ok Token Monitor"
            open_order(sim)
            tap_at(sim, 335, 406)
            assert sim_status(sim)["page"] == "DeviceOrder"
            tap_at(sim, 130, 406)

            extra = [dict(payload["devices"][0], id=f"{i:024x}", label=f"Extra {i}", tokens=i)
                     for i in range(1, 4)]
            inject(sim, dict(payload, devices=payload["devices"] + extra))
            open_order(sim)
            tap_at(sim, 277, 358)  # Footer space isn't a row or a move control.
            tap_at(sim, 335, 406)
            assert sim_status(sim)["device_order_count"] == 0
            open_order(sim)
            sim.touch(True, 230, 309)
            sim.run_for(.06)
            sim.touch(True, 230, 180)
            sim.run_for(.06)
            sim.touch(False)
            sim.run_for(.1)
            tap_at(sim, 277, 147)  # Move the fifth device up across the page boundary.
            tap_at(sim, 335, 406)
            assert sim_status(sim)["device_order_count"] == 5
            open_order(sim)
            tap_at(sim, 233, 406)
            tap_at(sim, 335, 406)

            inject(sim, payload)
            sim.run_for(.1)
            original = device_rows_pixels(sim)
            open_order(sim)
            tap_at(sim, 277, 208)
            sim.screenshot(output / "41-local-device-order-zh.png")
            tap_at(sim, 335, 406)
            status = sim_status(sim)
            assert status["page"] == "Devices" and status["device_order_count"] == 2
            assert status["snapshot_as_of"] == now
            changed = device_rows_pixels(sim)
            assert changed != original
            sim.screenshot(output / "42-local-devices-reordered-zh.png")

            assert sim.console("tm source phone") == "@ok Token Monitor"
            assert sim.console("tm phone-link up") == "@ok Token Monitor"
            inject(sim, payload, phone=True)
            sim.run_for(.1)
            assert device_rows_pixels(sim) == original
            assert sim.console("tm source relay") == "@ok Token Monitor"
            assert sim.console(second) == "@ok Token Monitor"
            inject(sim, payload)
            sim.run_for(.1)
            assert device_rows_pixels(sim) == original
            assert sim.console(first) == "@ok Token Monitor"
        finally:
            sim.close()

        sim = Simulator(board="sim-466x466-round", state_dir=state)
        try:
            sim.start()
            assert sim.console("tm mode watch") == "@ok simulator mode"
            assert sim.wait_for(lambda: sim_status(sim)["visible"], timeout=8)
            assert sim_status(sim)["device_order_count"] == 2
            inject(sim, payload)
            assert sim.console("tm previous") == "@ok Token Monitor"
            sim.run_for(.1)
            assert device_rows_pixels(sim) == changed
            open_order(sim)
            tap_at(sim, 233, 406)
            tap_at(sim, 335, 406)
            assert sim_status(sim)["device_order_count"] == 0
            assert device_rows_pixels(sim) == original
        finally:
            sim.close()


def standalone(body, recovered, output):
    from hermes_gadget.sim import Simulator
    from tempfile import TemporaryDirectory

    with TemporaryDirectory(prefix="stopwatch-tests-") as directory:
        state_dir = Path(directory)
        sim = Simulator(board="sim-466x466-round", state_dir=state_dir)
        try:
            sim.start()
            assert sim.console("tm mode watch") == "@ok simulator mode"
            assert sim.wait_for(lambda: sim_status(sim)["visible"], timeout=8)
            same_ui(sim, body, recovered, output)
            standalone_menu(sim, output)
            before = sim_status(sim)["refresh_requested"]
            sim.tap("talk")
            sim.run_for(0.10)
            assert sim_status(sim)["refresh_requested"] == before + 1
            settings_ui(sim, output)
            quota_split(sim, output)
            ambient_ui(sim, body, output)
        finally:
            sim.close()
        restarted = Simulator(board="sim-466x466-round", state_dir=state_dir)
        try:
            restarted.start()
            assert restarted.console("tm mode watch") == "@ok simulator mode"
            state = sim_status(restarted)
            assert state["language"] == "zh" and state["interval_seconds"] == 120
            assert state["relay_configured"] and state["authenticated"]
            assert state["ring_provider"] == "OpenCode"
            assert state["ambient_mode"] == "usb" and state["ambient_delay_seconds"] == 10
            assert state["ambient_duration_seconds"] == 0
            assert state["power_led"] is False
            assert restarted.console("tm language en") == "@ok Token Monitor"
            assert restarted.console("tm interval 60") == "@ok Token Monitor"
            state = sim_status(restarted)
            assert state["language"] == "en" and state["interval_seconds"] == 60
            assert restarted.console("tm language zh") == "@ok Token Monitor"
            assert restarted.console("tm interval 900") == "@ok Token Monitor"
            assert restarted.console("factory-reset").startswith("@ok factory-reset")
        finally:
            restarted.close()
        reset = Simulator(board="sim-466x466-round", state_dir=state_dir)
        try:
            reset.start()
            assert reset.console("tm mode watch") == "@ok simulator mode"
            state = sim_status(reset)
            assert state["language"] == "en" and state["interval_seconds"] == 60
            assert state["ring_provider"] == ""
            assert state["quota_view"] == "short"
            assert state["ambient_mode"] == "off" and state["ambient_delay_seconds"] == 30
            assert state["ambient_duration_seconds"] == 0
            assert state["power_led"] is True
            assert not state["relay_configured"] and not state["authenticated"]
        finally:
            reset.close()

        # Upgrade the old split settings, then persist changes through the shared setting.
        (state_dir / "nvs.json").write_text(json.dumps({"tm_lang": "zh", "language": "en"}), encoding="utf-8")
        upgraded = Simulator(board="sim-466x466-round", state_dir=state_dir)
        try:
            upgraded.start()
            assert upgraded.console("tm mode watch") == "@ok simulator mode"
            assert sim_status(upgraded)["language"] == gadget_language(upgraded) == "zh"
            assert "tm_lang" not in upgraded.storage.data
            assert upgraded.console("set language en") == "@ok language"
            assert sim_status(upgraded)["language"] == "en"
        finally:
            upgraded.close()


def combined(url, token, body, output, publish_reply, finish_reply):
    from hermes_gadget.sim import Simulator

    sim = Simulator(url=url, token=token, board="sim-466x466-round", state_dir=output / "personal-nvs")
    try:
        sim.start()
        assert sim.wait_screen("ready", timeout=12)
        assert sim.console("tm mode combined") == "@ok simulator mode"
        extra = json.loads(body)
        extra["limits"].extend({"label": name + " #2 weekly", "pct": 65, "period": "week"}
                               for name in ("OpenAI", "Cursor", "Gemini", "OpenCode", "GitHub Copilot"))
        assert sim.console("tm inject " + json.dumps(extra, separators=(",", ":"))) == "@ok snapshot"
        swipe_left(sim)
        assert sim_status(sim)["page"] == "Quotas"
        tap_at(sim, 300, 132)
        tap_at(sim, 233, 365)
        assert sim_status(sim)["detail_page"] == 1
        open_main_menu(sim)
        sim.screenshot(output / "26-personal-main-menu-en.png")
        menu_row(sim, 1, personal=True)
        assert sim_status(sim)["page"] == "HermesMenu"
        sim.screenshot(output / "27-hermes-menu-en.png")
        menu_row(sim, 1)
        assert sim.wait_screen("settings", timeout=3) and not sim_status(sim)["visible"]
        assert sim.console("settings close") == "@ok settings closed"
        assert sim_status(sim)["page"] == "HermesMenu" and sim_status(sim)["visible"]
        tap_at(sim, 111, 91)
        menu_row(sim, 0, personal=True)
        menu_row(sim, 0)
        state = sim_status(sim)
        assert state["page"] == "Quotas" and state["quota_view"] == "cycle" and state["detail_page"] == 1
        open_main_menu(sim)
        sim.set_power({"external_power": True})
        assert sim.console("tm ambient usb") == "@ok Token Monitor"
        assert sim.console("tm ambient-delay 10") == "@ok Token Monitor"
        advance(sim, 10)
        assert sim_status(sim)["display_mode"] == "ambient"
        tap_at(sim, 234, 138)
        state = sim_status(sim)
        assert state["display_mode"] == "active" and state["page"] == "MainMenu"
        advance(sim, 10)
        assert sim_status(sim)["display_mode"] == "ambient"
        sim.press("talk")
        assert sim.wait_screen("listening", timeout=5)
        assert sim_status(sim)["display_mode"] == "active" and sim.peripherals.backlight > 10
        assert not sim_status(sim)["visible"]
        sim.screenshot(output / "6-personal-listening.png")
        sim.run_for(0.45)
        sim.release("talk")
        assert sim.wait_screen("ready", timeout=20)
        assert sim.wait_for(lambda: sim_status(sim)["visible"], timeout=30)
        state = sim_status(sim)
        assert state["page"] == "MainMenu" and state["display_mode"] == "active"
        assert state["dashboard_page"] == "Quotas" and state["quota_view"] == "cycle" and state["detail_page"] == 1
        menu_row(sim, 0, personal=True)
        menu_row(sim, 0)
        assert sim_status(sim)["page"] == "Quotas" and sim_status(sim)["detail_page"] == 1
        sim.screenshot(output / "7-personal-return.png")
        assert sim.console("set language en") == "@ok language"
        assert sim_status(sim)["language"] == "en"
        tap_at(sim, 350, 91)
        tap_at(sim, 305, 150)
        assert sim_status(sim)["language"] == gadget_language(sim) == "zh"
        sim.screenshot(output / "13-shared-language-zh.png")
        assert sim.console("tm back") == "@ok Token Monitor"
        assert sim.console("settings") == "@ok settings"
        assert sim.wait_screen("settings", timeout=4)
        sim.screenshot(output / "14-hermes-settings-zh.png")
        # In the round simulator, Language is five offered rows before Volume.
        for _ in range(5):
            sim.tap("up")
            sim.run_for(0.08)
        sim.run_for(0.30)
        sim.screenshot(output / "15-hermes-language-zh.png")
        sim.tap("talk")
        assert sim_status(sim)["language"] == gadget_language(sim) == "en"
        sim.tap("talk")
        assert sim_status(sim)["language"] == gadget_language(sim) == "zh"
        assert sim.console("settings close") == "@ok settings closed"
        open_main_menu(sim)
        sim.screenshot(output / "28-personal-main-menu-zh.png")
        menu_row(sim, 0, personal=True)
        sim.screenshot(output / "31-monitor-menu-zh.png")
        tap_at(sim, 111, 91)
        menu_row(sim, 1, personal=True)
        assert sim_status(sim)["page"] == "HermesMenu"
        sim.screenshot(output / "29-hermes-menu-zh.png")
        tap_at(sim, 111, 91)
        tap_at(sim, 111, 91)
        assert sim_status(sim)["page"] == "Quotas"
        chinese = (
            "腕表已连上本地网关。\n"
            "这是一条中文回复。用量监控会保留你选择的额度页，腕表会自动翻页显示后续内容。\n"
            "圆屏会自动换行，数字和中文标点也可以一起显示。今天的示例额度是 70%。\n"
            "这是第二页的内容。屏幕上会保留前后句的顺序，方便在腕表上读完一段回复。"
        )
        publish_reply(chinese)
        assert sim.wait_for(lambda: (sim.last_received("reply") or {}).get("text") == chinese, timeout=6)
        assert sim.wait_screen("responding", timeout=4)
        assert not sim_status(sim)["visible"]
        sim.screenshot(output / "16-hermes-reply-zh.png")
        finish_reply()
        assert sim.wait_screen("ready", timeout=4)
        assert not sim_status(sim)["visible"]
        first_body = sim.rgb888(170, 355)
        assert sim.wait_for(lambda: sim.rgb888(170, 355) != first_body, timeout=12)
        assert not sim_status(sim)["visible"]
        sim.screenshot(output / "17-hermes-reply-page-2-zh.png")
        assert sim.wait_for(lambda: sim_status(sim)["visible"], timeout=25)
        assert sim_status(sim)["page"] == "Quotas"
    finally:
        sim.close()


def connection_recovery(url, token, output, phone_body):
    from hermes_gadget.sim import Simulator
    from tempfile import TemporaryDirectory

    clock = [int(time.time())]
    mock, handler = upstream(clock[0])
    direct = build_opener(ProxyHandler({}))
    with running(mock), TemporaryDirectory(prefix="stopwatch-recovery-") as directory:
        source = hub_reader(f"http://127.0.0.1:{mock.server_port}", "fixture-hub", allow_http=True)
        with running(serve(("127.0.0.1", 0), Feed(source, now=lambda: clock[0]), "fixture-watch")) as relay:
            endpoint = f"http://127.0.0.1:{relay.server_port}{SNAPSHOT_PATH}"
            sim = Simulator(url=url, token=token, board="sim-466x466-round", state_dir=Path(directory))
            try:
                def expect(wifi, relay_state, hermes):
                    state = sim_status(sim)
                    assert state["visible"] and state["wifi_online"] is wifi, state
                    assert state["relay_state"] == relay_state and state["hermes_state"] == hermes, state
                    return state

                def fetch_relay(status=200, *, authorized=True):
                    # The host simulator uses its injection hook for ESP HTTP completions.
                    # Fetch from the real local Relay and pass its actual outcome to the firmware core.
                    assert sim_status(sim)["relay_poll_ready"]
                    assert sim.console("tm inject-start") == "@ok simulated relay refresh"
                    assert sim_status(sim)["relay_state"] == "refreshing"
                    headers = {"Authorization": "Bearer fixture-watch"} if authorized else {}
                    try:
                        with direct.open(Request(endpoint, headers=headers), timeout=3) as response:
                            assert response.status == status
                            body = response.read().decode("ascii")
                    except HTTPError as error:
                        assert error.code == status
                        error.close()
                        assert sim.console(f"tm inject-status {status}") == "@ok simulated relay failure"
                    else:
                        assert sim.console("tm inject " + body) == "@ok snapshot"

                sim.start()
                assert sim.wait_screen("ready", timeout=12)
                assert sim.console("tm mode combined") == "@ok simulator mode"
                assert sim.console("set charging_notice off") == "@ok charging_notice"
                assert sim.console("tm language zh") == "@ok Token Monitor"
                assert sim.console(f"tm lab {endpoint}") == "@ok Token Monitor"
                fetch_relay()
                open_main_menu(sim)
                initial = expect(True, "current", "online")
                sim.screenshot(output / "32-status-online-zh.png")

                sim.set_network(False)
                offline = expect(False, "cached", "offline")
                assert not offline["relay_poll_ready"]
                assert offline["snapshot_as_of"] == initial["snapshot_as_of"]
                assert offline["refresh_requested"] == initial["refresh_requested"] + 1
                sim.screenshot(output / "33-status-wifi-offline-zh.png")

                sim.set_network(True)
                waiting = sim_status(sim)
                assert waiting["wifi_online"] and waiting["relay_state"] == "cached"
                assert waiting["refresh_requested"] == offline["refresh_requested"] + 1
                assert sim.wait_for(lambda: sim_status(sim)["hermes_state"] == "online", timeout=12)
                clock[0] += 31
                fetch_relay()
                recovered = expect(True, "current", "online")
                assert recovered["snapshot_as_of"] > initial["snapshot_as_of"]

                fetch_relay(401, authorized=False)
                rejected = expect(True, "auth_failed", "online")
                assert rejected["snapshot_as_of"] == recovered["snapshot_as_of"]
                sim.screenshot(output / "34-status-relay-auth-zh.png")

                handler.available = False
                clock[0] += 31
                fetch_relay(502)
                assert expect(True, "unavailable", "online")["snapshot_as_of"] == recovered["snapshot_as_of"]
                handler.available = True
                fetch_relay()
                assert expect(True, "current", "online")["snapshot_as_of"] > recovered["snapshot_as_of"]

                assert sim.console("set token fixture-gadget-rejected") == "@ok token"
                assert sim.wait_for(lambda: sim_status(sim)["hermes_state"] == "auth_failed", timeout=10)
                assert (sim.last_received("error") or {}).get("code") == "bad_token"
                errored = expect(True, "current", "auth_failed")
                assert errored["page"] == "MainMenu"
                sim.screenshot(output / "35-status-hermes-auth-zh.png")

                menu_row(sim, 0, personal=True)
                menu_row(sim, 0)
                state = expect(True, "current", "auth_failed")
                assert state["page"] == "Overview"
                tap_at(sim, 233, 407)
                assert sim_status(sim)["refresh_requested"] == state["refresh_requested"] + 1
                clock[0] += 31
                fetch_relay()
                refreshed = expect(True, "current", "auth_failed")
                assert refreshed["page"] == "Overview" and refreshed["snapshot_as_of"] > state["snapshot_as_of"]
                sim.screenshot(output / "36-dashboard-during-hermes-auth-zh.png")

                assert sim.console("set token " + token) == "@ok token"
                assert sim.wait_for(lambda: sim_status(sim)["hermes_state"] == "online", timeout=12)
                assert expect(True, "current", "online")["page"] == "Overview"
                open_main_menu(sim)
                sim.screenshot(output / "37-status-recovered-zh.png")
                assert sim.console("tm source phone") == "@ok Token Monitor"
                assert sim.console("tm phone-link up") == "@ok Token Monitor"
                assert sim.console("tm inject-phone " + phone_body) == "@ok snapshot"
                assert expect(True, "current", "online")["data_source"] == "phone"
                sim.screenshot(output / "41-phone-hermes-online-zh.png")
                assert sim.console("tm source relay") == "@ok Token Monitor"
                fetch_relay()
            finally:
                sim.close()


async def gateway(body, output, phone_body):
    from hermes_gadget.devserver import serve as devserver
    from hermes_gadget_plugin import textfmt

    loop = asyncio.get_running_loop()
    ready = loop.create_future()
    token = "fixture-gadget"
    task = asyncio.create_task(devserver(
        "127.0.0.1", 0, "/gadget", output / "gateway",
        require_pairing=False, loopback=True, token=token,
        interactive=False, ready=ready,
    ))
    try:
        hub = await asyncio.wait_for(ready, 6)

        turn = "local-chinese-preview"

        async def send(text):
            session, = hub.sessions.values()
            assert session.charset == "cjk"
            shaped = textfmt.for_device(text, session.charset)
            assert shaped == text
            await session.turn_start(turn)
            await session.send_reply(shaped, turn=turn)

        async def finish():
            session, = hub.sessions.values()
            await session.turn_end(turn, "success")

        def publish_reply(text):
            asyncio.run_coroutine_threadsafe(send(text), loop).result(timeout=6)

        def finish_reply():
            asyncio.run_coroutine_threadsafe(finish(), loop).result(timeout=6)

        url = f"ws://127.0.0.1:{hub.bound_port}/gadget"
        await asyncio.to_thread(menu_battery_ui, body, output, "combined", url=url, token=token)
        await asyncio.to_thread(combined, url, token, body, output, publish_reply, finish_reply)
        await asyncio.to_thread(connection_recovery, url, token, output, phone_body)
        print("PASS: independent Wi-Fi, Relay and Hermes states; dashboard refresh during Hermes rejection; recovery",
              flush=True)
    finally:
        task.cancel()
        with contextlib.suppress(asyncio.CancelledError):
            await task


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=Path("build/sim-check"))
    parser.add_argument("--relay-only", action="store_true")
    parser.add_argument("--phone-snapshot", type=Path, help="Synthetic JSON from the Companion v1 codec")
    args = parser.parse_args()
    # Keep localhost requests out of any desktop proxy.
    for env in ("NO_PROXY", "no_proxy"):
        os.environ[env] = ",".join(
            val for val in (os.environ.get(env), "127.0.0.1", "localhost") if val
        )
    body, recovered = relay_checks()
    print("PASS: local Hub API -> relay auth, snapshot, outage, recovery", flush=True)
    if not args.relay_only:
        output = args.output.resolve()
        output.mkdir(parents=True, exist_ok=True)
        phone_body = args.phone_snapshot.read_text(encoding="utf-8") if args.phone_snapshot else recovered
        for mode in ("watch", "combined"):
            ring_on_startup(body, output, mode)
            phone_source_ui(body, phone_body, output, mode)
        print("PASS: bound quota ring on first snapshot and after restart, without opening Quotas", flush=True)
        print("PASS: BLE source selection, data without Wi-Fi, reconnect, persisted source and Relay fallback", flush=True)
        device_order_ui(output)
        print("PASS: Relay device order, reset, scope isolation, and phone order after switching sources", flush=True)
        menu_battery_ui(body, output, "watch")
        standalone(body, recovered, output)
        print("PASS: standalone round screen, main menu, device settings, cached data and ambient power/timers", flush=True)
        asyncio.run(gateway(body, output, phone_body))
        print("PASS: both menus draw normal, low, charging, and USB without charging", flush=True)
        print("PASS: personal menu, quota detail restore, ambient wake, voice from menu, shared locale and CJK reply", flush=True)
        print(f"Screenshots: {output}")


if __name__ == "__main__":
    main()
