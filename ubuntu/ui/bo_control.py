#!/usr/bin/env python3
"""Bang & Olufsen Audio Control — Native GTK4 + Libadwaita GUI for Ubuntu 24.04.

Controls the PipeWire True-Stereo DSP backend (`bo-dsp.service` & `bo-daemon.service`).
Closing this window leaves the background DSP running seamlessly.
"""

from __future__ import annotations

import json
import pathlib
import subprocess
import sys
import threading
import time

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")
from gi.repository import Adw, Gdk, GLib, Gtk


REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
PROFILES_DIR = REPO_ROOT / "ubuntu" / "profiles"
RENDER_CFG = REPO_ROOT / "ubuntu" / "pipewire" / "render_config.py"
DAEMON_PY = REPO_ROOT / "ubuntu" / "daemon" / "bo_daemon.py"
CONFIG_DIR = pathlib.Path.home() / ".config" / "bang-olufsen-ubuntu"
STATE_FILE = CONFIG_DIR / "state.json"

DEFAULT_STATE = {
    "enabled": True,
    "preset": "music",
    "boost_db": 3.5,
    "bass_db": 0.0,
    "clarity_db": 0.0,
}

CUSTOM_CSS = """
window.bo-window {
    background-color: #131417;
    color: #f2f2f4;
}
.bo-header-bar {
    background-color: #131417;
    box-shadow: none;
}
.bo-card {
    background-color: #1c1d22;
    border: 1px solid rgba(255, 255, 255, 0.07);
    border-radius: 16px;
    padding: 16px;
}
.bo-brand {
    font-size: 20px;
    font-weight: 800;
    letter-spacing: 3px;
    color: #e6c687;
}
.bo-subtitle {
    font-size: 12px;
    color: #9a9da8;
}
.bo-section-title {
    font-size: 11px;
    font-weight: 700;
    letter-spacing: 1.4px;
    color: #9a9da8;
}
.bo-value-pill {
    background-color: rgba(212, 175, 106, 0.16);
    color: #f0d599;
    border-radius: 999px;
    padding: 3px 10px;
    font-size: 12px;
    font-weight: 700;
}
.bo-status-active {
    background-color: rgba(74, 222, 128, 0.14);
    color: #86efac;
    border: 1px solid rgba(74, 222, 128, 0.28);
    border-radius: 999px;
    padding: 5px 12px;
    font-size: 12px;
    font-weight: 600;
}
.bo-status-bypass {
    background-color: rgba(96, 165, 250, 0.15);
    color: #93c5fd;
    border: 1px solid rgba(96, 165, 250, 0.28);
    border-radius: 999px;
    padding: 5px 12px;
    font-size: 12px;
    font-weight: 600;
}
.bo-status-off {
    background-color: rgba(156, 163, 175, 0.14);
    color: #cbd5e1;
    border: 1px solid rgba(156, 163, 175, 0.24);
    border-radius: 999px;
    padding: 5px 12px;
    font-size: 12px;
    font-weight: 600;
}
button.bo-preset-btn {
    background-color: #23252c;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 12px;
    padding: 12px 10px;
    color: #d6d8e0;
}
button.bo-preset-btn:hover {
    background-color: #2b2d36;
}
button.bo-preset-btn.bo-preset-active {
    background-color: rgba(212, 175, 106, 0.18);
    border: 1px solid #d4af6a;
    color: #f7e4b9;
}
.bo-preset-name {
    font-size: 14px;
    font-weight: 700;
}
.bo-preset-desc {
    font-size: 11px;
    color: #9a9da8;
}
scale trough highlight {
    background-color: #d4af6a;
}
scale slider {
    background-color: #f0d599;
    border: 2px solid #1c1d22;
}
switch:checked {
    background-color: #d4af6a;
}
.bo-footer {
    font-size: 11px;
    color: #7d818d;
}
"""


def run_out(cmd: list[str]) -> str:
    try:
        return subprocess.check_output(cmd, text=True, stderr=subprocess.DEVNULL).strip()
    except Exception:
        return ""


def load_state() -> dict:
    st = dict(DEFAULT_STATE)
    if STATE_FILE.exists():
        try:
            st.update(json.loads(STATE_FILE.read_text()))
        except Exception:
            pass
    return st


def save_state(st: dict) -> None:
    CONFIG_DIR.mkdir(parents=True, exist_ok=True)
    STATE_FILE.write_text(json.dumps(st, indent=2) + "\n")


def query_live_status() -> tuple[str, str, str]:
    """Returns (badge_text, css_class, footer_text)."""
    st = load_state()
    dsp_ok = run_out(["systemctl", "--user", "is-active", "bo-dsp.service"]) == "active"
    daemon_ok = run_out(["systemctl", "--user", "is-active", "bo-daemon.service"]) == "active"
    default_sink = run_out(["pactl", "get-default-sink"])

    sinks_raw = run_out(["pactl", "list", "sinks"])
    hw_port = "Speaker"
    in_hw = False
    for line in sinks_raw.splitlines():
        s = line.strip()
        if s.startswith("Name:"):
            name = s.split(":", 1)[1].strip()
            in_hw = name.startswith("alsa_output.pci-") and "hdmi" not in name.lower()
        elif in_hw and s.startswith("Active Port:"):
            hw_port = s.split(":", 1)[1].strip()
            break

    if default_sink == "bang_olufsen_sink" and st.get("enabled", True):
        badge = f"●  Active — Internal Speaker ({st.get('preset', 'music').capitalize()})"
        cls = "bo-status-active"
    elif default_sink.startswith("bluez_output."):
        badge = "●  Auto-Bypass — Bluetooth Audio"
        cls = "bo-status-bypass"
    elif "headphone" in hw_port.lower():
        badge = "●  Auto-Bypass — Headphones (3.5mm)"
        cls = "bo-status-bypass"
    elif not st.get("enabled", True):
        badge = "○  DSP Off — Hardware Bypass"
        cls = "bo-status-off"
    else:
        badge = f"○  Bypass — {hw_port}"
        cls = "bo-status-off"

    svc_txt = "Active (auto-start on reboot)" if (dsp_ok and daemon_ok) else "Service inactive — run ubuntu/install.sh"
    return badge, cls, f"Backend: {svc_txt}  •  Menutup jendela ini tidak mematikan suara B&O"


class BoControlWindow(Adw.ApplicationWindow):
    def __init__(self, app: Adw.Application) -> None:
        super().__init__(application=app, title="Bang & Olufsen Audio")
        self.set_default_size(460, 620)
        self.set_resizable(False)
        self.add_css_class("bo-window")

        self.state = load_state()
        self._apply_lock = threading.Lock()
        self._debounce_id: int | None = None
        self._updating_ui = False

        root = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=0)

        header = Adw.HeaderBar()
        header.add_css_class("bo-header-bar")
        header.set_title_widget(Gtk.Label(label=""))
        root.append(header)

        content = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=14)
        content.set_margin_start(20)
        content.set_margin_end(20)
        content.set_margin_top(2)
        content.set_margin_bottom(18)
        root.append(content)

        # --- Hero Header Card ---
        hero = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
        hero.add_css_class("bo-card")

        top_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=12)
        title_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=3)
        title_box.set_hexpand(True)

        brand = Gtk.Label(label="BANG & OLUFSEN", xalign=0)
        brand.add_css_class("bo-brand")
        sub = Gtk.Label(label="HP Pavilion Aero 13 • PipeWire True-Stereo DSP", xalign=0)
        sub.add_css_class("bo-subtitle")
        title_box.append(brand)
        title_box.append(sub)
        top_row.append(title_box)

        self.power_switch = Gtk.Switch()
        self.power_switch.set_valign(Gtk.Align.CENTER)
        self.power_switch.set_active(bool(self.state["enabled"]))
        self.power_switch.connect("state-set", self._on_power_toggled)
        top_row.append(self.power_switch)
        hero.append(top_row)

        self.status_badge = Gtk.Label(label="Memeriksa status audio...", xalign=0)
        self.status_badge.set_halign(Gtk.Align.START)
        self.status_badge.add_css_class("bo-status-active")
        hero.append(self.status_badge)
        content.append(hero)

        # --- Sound Profile Card ---
        preset_card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        preset_card.add_css_class("bo-card")
        sec1 = Gtk.Label(label="SOUND PROFILE", xalign=0)
        sec1.add_css_class("bo-section-title")
        preset_card.append(sec1)

        preset_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
        preset_row.set_homogeneous(True)
        self.preset_buttons: dict[str, Gtk.Button] = {}
        presets_meta = [
            ("music", "Music", "Windows 11 Exact"),
            ("movie", "Movie", "Wide & Warm"),
            ("voice", "Voice", "Clear Vocals"),
        ]
        for key, title, desc in presets_meta:
            btn = Gtk.Button()
            btn.add_css_class("bo-preset-btn")
            vbox = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=3)
            vbox.set_halign(Gtk.Align.CENTER)
            l1 = Gtk.Label(label=title)
            l1.add_css_class("bo-preset-name")
            l2 = Gtk.Label(label=desc)
            l2.add_css_class("bo-preset-desc")
            vbox.append(l1)
            vbox.append(l2)
            btn.set_child(vbox)
            btn.connect("clicked", self._on_preset_clicked, key)
            self.preset_buttons[key] = btn
            preset_row.append(btn)

        preset_card.append(preset_row)
        content.append(preset_card)

        # --- Loudness Boost Card ---
        boost_card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        boost_card.add_css_class("bo-card")

        boost_hdr = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        sec2 = Gtk.Label(label="LOUDNESS & VOLUME BOOST", xalign=0)
        sec2.add_css_class("bo-section-title")
        sec2.set_hexpand(True)
        self.boost_val_lbl = Gtk.Label(label=f"{self.state['boost_db']:+.1f} dB")
        self.boost_val_lbl.add_css_class("bo-value-pill")
        boost_hdr.append(sec2)
        boost_hdr.append(self.boost_val_lbl)
        boost_card.append(boost_hdr)

        boost_hint = Gtk.Label(
            label="Memperkuat keluaran speaker secara aman dengan Stereo Peak Limiter anti-pecah",
            xalign=0,
            wrap=True,
        )
        boost_hint.add_css_class("bo-subtitle")
        boost_card.append(boost_hint)

        self.boost_scale = self._make_scale(0.0, 10.0, 0.5, float(self.state["boost_db"]))
        self.boost_scale.add_mark(0.0, Gtk.PositionType.BOTTOM, "0 dB")
        self.boost_scale.add_mark(3.5, Gtk.PositionType.BOTTOM, "Rec")
        self.boost_scale.add_mark(7.0, Gtk.PositionType.BOTTOM, "+7 dB")
        self.boost_scale.add_mark(10.0, Gtk.PositionType.BOTTOM, "Max")
        self.boost_scale.connect("value-changed", self._on_slider_changed, "boost_db", self.boost_val_lbl)
        boost_card.append(self.boost_scale)
        content.append(boost_card)

        # --- Tone Fine-Tune Card ---
        tone_card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        tone_card.add_css_class("bo-card")

        tone_hdr = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        sec3 = Gtk.Label(label="TONE FINE-TUNE", xalign=0)
        sec3.add_css_class("bo-section-title")
        sec3.set_hexpand(True)
        reset_btn = Gtk.Button(label="Reset Default")
        reset_btn.add_css_class("flat")
        reset_btn.connect("clicked", self._on_reset_clicked)
        tone_hdr.append(sec3)
        tone_hdr.append(reset_btn)
        tone_card.append(tone_hdr)

        # Bass slider
        bass_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        bass_lbl = Gtk.Label(label="Bass Warmth (240 Hz)", xalign=0)
        bass_lbl.set_hexpand(True)
        self.bass_val_lbl = Gtk.Label(label=f"{self.state['bass_db']:+.1f} dB")
        self.bass_val_lbl.add_css_class("bo-value-pill")
        bass_row.append(bass_lbl)
        bass_row.append(self.bass_val_lbl)
        tone_card.append(bass_row)

        self.bass_scale = self._make_scale(-4.0, 5.0, 0.5, float(self.state["bass_db"]))
        self.bass_scale.connect("value-changed", self._on_slider_changed, "bass_db", self.bass_val_lbl)
        tone_card.append(self.bass_scale)

        # Clarity slider
        clar_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        clar_lbl = Gtk.Label(label="Crystal Clarity (7.5 kHz)", xalign=0)
        clar_lbl.set_hexpand(True)
        self.clar_val_lbl = Gtk.Label(label=f"{self.state['clarity_db']:+.1f} dB")
        self.clar_val_lbl.add_css_class("bo-value-pill")
        clar_row.append(clar_lbl)
        clar_row.append(self.clar_val_lbl)
        tone_card.append(clar_row)

        self.clar_scale = self._make_scale(-4.0, 5.0, 0.5, float(self.state["clarity_db"]))
        self.clar_scale.connect("value-changed", self._on_slider_changed, "clarity_db", self.clar_val_lbl)
        tone_card.append(self.clar_scale)

        content.append(tone_card)

        # --- Footer ---
        self.footer_lbl = Gtk.Label(label="", xalign=0.5, wrap=True)
        self.footer_lbl.add_css_class("bo-footer")
        content.append(self.footer_lbl)

        self.set_content(root)
        self._sync_preset_buttons()
        self._refresh_status_async()
        GLib.timeout_add(1800, self._poll_status)

    def _make_scale(self, low: float, high: float, step: float, val: float) -> Gtk.Scale:
        adj = Gtk.Adjustment(value=val, lower=low, upper=high, step_increment=step, page_increment=1.0)
        sc = Gtk.Scale(orientation=Gtk.Orientation.HORIZONTAL, adjustment=adj)
        sc.set_digits(1)
        sc.set_draw_value(False)
        sc.set_hexpand(True)
        return sc

    def _sync_preset_buttons(self) -> None:
        cur = self.state.get("preset", "music")
        for key, btn in self.preset_buttons.items():
            if key == cur:
                btn.add_css_class("bo-preset-active")
            else:
                btn.remove_css_class("bo-preset-active")

    def _on_power_toggled(self, _sw: Gtk.Switch, active: bool) -> bool:
        if self._updating_ui:
            return False
        self.state["enabled"] = bool(active)
        self._apply_backend_async(restart_dsp=False)
        return False

    def _on_preset_clicked(self, _btn: Gtk.Button, preset: str) -> None:
        self.state["preset"] = preset
        self.state["enabled"] = True
        self._updating_ui = True
        self.power_switch.set_active(True)
        self._updating_ui = False
        self._sync_preset_buttons()
        self._apply_backend_async(restart_dsp=True)

    def _on_slider_changed(self, scale: Gtk.Scale, key: str, lbl: Gtk.Label) -> None:
        val = round(scale.get_value() * 2.0) / 2.0
        lbl.set_label(f"{val:+.1f} dB")
        if self._updating_ui:
            return
        self.state[key] = val
        if self._debounce_id is not None:
            GLib.source_remove(self._debounce_id)
        self._debounce_id = GLib.timeout_add(260, self._flush_slider_apply)

    def _flush_slider_apply(self) -> bool:
        self._debounce_id = None
        self._apply_backend_async(restart_dsp=True)
        return False

    def _on_reset_clicked(self, _btn: Gtk.Button) -> None:
        self._updating_ui = True
        self.state["boost_db"] = 3.5
        self.state["bass_db"] = 0.0
        self.state["clarity_db"] = 0.0
        self.boost_scale.set_value(3.5)
        self.bass_scale.set_value(0.0)
        self.clar_scale.set_value(0.0)
        self.boost_val_lbl.set_label("+3.5 dB")
        self.bass_val_lbl.set_label("+0.0 dB")
        self.clar_val_lbl.set_label("+0.0 dB")
        self._updating_ui = False
        self._apply_backend_async(restart_dsp=True)

    def _apply_backend_async(self, restart_dsp: bool) -> None:
        snap = dict(self.state)

        def worker() -> None:
            with self._apply_lock:
                save_state(snap)
                if restart_dsp:
                    subprocess.run(
                        [
                            sys.executable,
                            str(RENDER_CFG),
                            "--preset",
                            str(snap["preset"]),
                            "--boost",
                            str(snap["boost_db"]),
                            "--bass",
                            str(snap["bass_db"]),
                            "--clarity",
                            str(snap["clarity_db"]),
                        ],
                        stdout=subprocess.DEVNULL,
                        stderr=subprocess.DEVNULL,
                    )
                    subprocess.run(
                        ["systemctl", "--user", "restart", "bo-dsp.service"],
                        stdout=subprocess.DEVNULL,
                        stderr=subprocess.DEVNULL,
                    )
                    time.sleep(0.32)
                subprocess.run(
                    [sys.executable, str(DAEMON_PY), "--once"],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                )
            GLib.idle_add(self._refresh_status_async)

        threading.Thread(target=worker, daemon=True).start()

    def _poll_status(self) -> bool:
        self._refresh_status_async()
        return True

    def _refresh_status_async(self) -> None:
        def worker() -> None:
            badge, cls, footer = query_live_status()
            GLib.idle_add(self._update_status_ui, badge, cls, footer)

        threading.Thread(target=worker, daemon=True).start()

    def _update_status_ui(self, badge: str, cls: str, footer: str) -> bool:
        self.status_badge.set_label(badge)
        for c in ("bo-status-active", "bo-status-bypass", "bo-status-off"):
            self.status_badge.remove_css_class(c)
        self.status_badge.add_css_class(cls)
        self.footer_lbl.set_label(footer)
        return False


class BoControlApp(Adw.Application):
    def __init__(self) -> None:
        super().__init__(application_id="io.github.bang_olufsen_ubuntu.Control")

    def do_activate(self) -> None:
        sm = Adw.StyleManager.get_default()
        sm.set_color_scheme(Adw.ColorScheme.FORCE_DARK)

        css = Gtk.CssProvider()
        css.load_from_string(CUSTOM_CSS)
        Gtk.StyleContext.add_provider_for_display(
            Gdk.Display.get_default(), css, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION
        )

        win = self.props.active_window
        if not win:
            win = BoControlWindow(self)
        win.present()


def main() -> None:
    app = BoControlApp()
    app.run(sys.argv)


if __name__ == "__main__":
    main()
