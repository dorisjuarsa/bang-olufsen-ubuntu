#!/usr/bin/env python3
"""Bang & Olufsen Audio Control v1.1 — Native GTK4 + Libadwaita GUI for Ubuntu 24.04.

Controls the PipeWire True-Stereo DSP backend (`bo-dsp.service` & `bo-daemon.service`).
Features effortless 1-click Sound Profiles + Default B&O / Pure Windows 11 buttons,
with optional collapsible Advanced Manual Tuning sliders.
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
RENDER_CFG = REPO_ROOT / "ubuntu" / "pipewire" / "render_config.py"
DAEMON_PY = REPO_ROOT / "ubuntu" / "daemon" / "bo_daemon.py"
CONFIG_DIR = pathlib.Path.home() / ".config" / "bang-olufsen-ubuntu"
STATE_FILE = CONFIG_DIR / "state.json"

PRESET_DEFAULTS = {
    "music": {
        "preset": "music",
        "boost_db": 4.0,
        "subbass_pct": 35.0,
        "width_pct": 115.0,
        "multiband": True,
        "bass_db": 0.0,
        "clarity_db": 0.0,
    },
    "movie": {
        "preset": "movie",
        "boost_db": 5.0,
        "subbass_pct": 50.0,
        "width_pct": 130.0,
        "multiband": True,
        "bass_db": 1.0,
        "clarity_db": 0.5,
    },
    "voice": {
        "preset": "voice",
        "boost_db": 4.5,
        "subbass_pct": 0.0,
        "width_pct": 100.0,
        "multiband": True,
        "bass_db": -1.0,
        "clarity_db": 1.5,
    },
}

PURE_WIN11_DEFAULT = {
    "preset": "music",
    "boost_db": 0.0,
    "subbass_pct": 0.0,
    "width_pct": 100.0,
    "multiband": False,
    "bass_db": 0.0,
    "clarity_db": 0.0,
}

DEFAULT_STATE = {"enabled": True, **PRESET_DEFAULTS["music"]}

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
    padding: 14px 16px;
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
    padding: 2px 10px;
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
    padding: 12px 8px;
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
button.bo-default-btn {
    background-color: #d4af6a;
    color: #141417;
    font-weight: 700;
    border-radius: 10px;
    padding: 9px 14px;
    border: none;
}
button.bo-default-btn:hover {
    background-color: #e4c27f;
}
button.bo-secondary-btn {
    background-color: #252730;
    color: #e2e4ec;
    font-weight: 600;
    border-radius: 10px;
    padding: 9px 14px;
    border: 1px solid rgba(255, 255, 255, 0.10);
}
button.bo-secondary-btn:hover {
    background-color: #2f323d;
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
        self.set_default_size(470, 560)
        self.set_resizable(True)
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

        self.scroller = Gtk.ScrolledWindow()
        self.scroller.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        self.scroller.set_vexpand(True)

        content = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
        content.set_margin_start(20)
        content.set_margin_end(20)
        content.set_margin_top(2)
        content.set_margin_bottom(18)
        self.scroller.set_child(content)
        root.append(self.scroller)

        # --- Hero Header Card ---
        hero = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        hero.add_css_class("bo-card")

        top_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=12)
        title_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=3)
        title_box.set_hexpand(True)

        brand = Gtk.Label(label="BANG & OLUFSEN", xalign=0)
        brand.add_css_class("bo-brand")
        sub = Gtk.Label(label="HP Pavilion Aero 13 • PipeWire True-Stereo DSP v1.1", xalign=0)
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

        # --- One-Click Sound Profiles & Default Buttons ---
        preset_card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        preset_card.add_css_class("bo-card")
        sec1 = Gtk.Label(label="PILIH PROFIL SUARA (OTOMATIS)", xalign=0)
        sec1.add_css_class("bo-section-title")
        preset_card.append(sec1)

        preset_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
        preset_row.set_homogeneous(True)
        self.preset_buttons: dict[str, Gtk.Button] = {}
        for key, title, desc in [
            ("music", "Music", "Seimbang & Jernih"),
            ("movie", "Movie", "Sinematik & Luas"),
            ("voice", "Voice", "Vokal Fokus"),
        ]:
            btn = Gtk.Button()
            btn.add_css_class("bo-preset-btn")
            vbox = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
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

        # Prominent 1-Click Default Buttons
        quick_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
        quick_row.set_homogeneous(True)

        self.default_btn = Gtk.Button(label="↺ Default B&O (Optimal)")
        self.default_btn.add_css_class("bo-secondary-btn")
        self.default_btn.connect("clicked", self._on_default_bo_clicked)
        quick_row.append(self.default_btn)

        self.pure_btn = Gtk.Button(label="Windows 11 Pure (Flat)")
        self.pure_btn.add_css_class("bo-secondary-btn")
        self.pure_btn.connect("clicked", self._on_pure_win11_clicked)
        quick_row.append(self.pure_btn)

        preset_card.append(quick_row)

        self.summary_lbl = Gtk.Label(label="", xalign=0, wrap=True)
        self.summary_lbl.add_css_class("bo-subtitle")
        preset_card.append(self.summary_lbl)
        content.append(preset_card)

        # --- Collapsible Manual Tuning (Optional) ---
        adv_card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        adv_card.add_css_class("bo-card")

        expander = Gtk.Expander(label="Manual Tuning (Opsional)")
        expander.set_expanded(False)

        adv_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        adv_box.set_margin_top(10)

        self.boost_val_lbl, self.boost_scale = self._add_slider(
            adv_box,
            "Loudness & Volume Boost",
            0.0,
            10.0,
            0.5,
            float(self.state["boost_db"]),
            "boost_db",
            lambda v: f"{v:+.1f} dB",
            step_snap=0.5,
        )
        self.sub_val_lbl, self.sub_scale = self._add_slider(
            adv_box,
            "Psychoacoustic Sub-Bass (Warm Harmonics)",
            0.0,
            100.0,
            5.0,
            float(self.state["subbass_pct"]),
            "subbass_pct",
            lambda v: f"{v:.0f}%",
            step_snap=5.0,
        )
        self.wid_val_lbl, self.wid_scale = self._add_slider(
            adv_box,
            "Stereo Soundstage Width (>300 Hz)",
            80.0,
            150.0,
            5.0,
            float(self.state["width_pct"]),
            "width_pct",
            lambda v: f"{v:.0f}%",
            step_snap=5.0,
        )
        self.bass_val_lbl, self.bass_scale = self._add_slider(
            adv_box,
            "Bass Warmth (240 Hz)",
            -4.0,
            5.0,
            0.5,
            float(self.state["bass_db"]),
            "bass_db",
            lambda v: f"{v:+.1f} dB",
            step_snap=0.5,
        )
        self.clar_val_lbl, self.clar_scale = self._add_slider(
            adv_box,
            "Crystal Clarity (7.5 kHz)",
            -4.0,
            5.0,
            0.5,
            float(self.state["clarity_db"]),
            "clarity_db",
            lambda v: f"{v:+.1f} dB",
            step_snap=0.5,
        )

        mb_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
        mb_text = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=1)
        mb_text.set_hexpand(True)
        mb_title = Gtk.Label(label="3-Band Multiband Dynamics", xalign=0)
        mb_sub = Gtk.Label(
            label="Jaga vokal tetap jernih & bebas pumping saat bass kencang",
            xalign=0,
            wrap=True,
        )
        mb_sub.add_css_class("bo-subtitle")
        mb_text.append(mb_title)
        mb_text.append(mb_sub)
        self.mb_switch = Gtk.Switch()
        self.mb_switch.set_valign(Gtk.Align.CENTER)
        self.mb_switch.set_active(bool(self.state.get("multiband", True)))
        self.mb_switch.connect("state-set", self._on_multiband_toggled)
        mb_row.append(mb_text)
        mb_row.append(self.mb_switch)
        adv_box.append(mb_row)

        expander.set_child(adv_box)
        adv_card.append(expander)
        content.append(adv_card)

        # --- Footer ---
        self.footer_lbl = Gtk.Label(label="", xalign=0.5, wrap=True)
        self.footer_lbl.add_css_class("bo-footer")
        content.append(self.footer_lbl)

        self.set_content(root)
        self._sync_ui_from_state()
        self._refresh_status_async()
        GLib.timeout_add(1800, self._poll_status)

    def _add_slider(self, parent, label_txt, low, high, step, val, key, fmt_fn, step_snap):
        row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        lbl = Gtk.Label(label=label_txt, xalign=0)
        lbl.set_hexpand(True)
        pill = Gtk.Label(label=fmt_fn(val))
        pill.add_css_class("bo-value-pill")
        row.append(lbl)
        row.append(pill)
        parent.append(row)

        adj = Gtk.Adjustment(value=val, lower=low, upper=high, step_increment=step, page_increment=step * 2)
        sc = Gtk.Scale(orientation=Gtk.Orientation.HORIZONTAL, adjustment=adj)
        sc.set_digits(1)
        sc.set_draw_value(False)
        sc.set_hexpand(True)
        sc.connect("value-changed", self._on_slider_changed, key, pill, fmt_fn, step_snap)

        # Prevent accidental mouse-wheel edits on sliders while preserving window scroll
        scroll_ctrl = Gtk.EventControllerScroll.new(Gtk.EventControllerScrollFlags.BOTH_AXES)
        scroll_ctrl.set_propagation_phase(Gtk.PropagationPhase.CAPTURE)
        scroll_ctrl.connect("scroll", self._on_scale_scroll_blocked)
        sc.add_controller(scroll_ctrl)

        parent.append(sc)
        return pill, sc

    def _on_scale_scroll_blocked(self, _ctrl, _dx: float, dy: float) -> bool:
        vadj = self.scroller.get_vadjustment()
        if vadj is not None:
            step = vadj.get_step_increment() or 36.0
            new_val = max(
                vadj.get_lower(),
                min(vadj.get_upper() - vadj.get_page_size(), vadj.get_value() + dy * step),
            )
            vadj.set_value(new_val)
        return True

    def _matches_profile(self, target: dict) -> bool:
        for k, v in target.items():
            cur = self.state.get(k)
            if isinstance(v, float):
                if cur is None or abs(float(cur) - v) > 0.05:
                    return False
            elif cur != v:
                return False
        return True

    def _update_mode_buttons(self) -> None:
        is_default = self._matches_profile(PRESET_DEFAULTS["music"])
        is_pure = self._matches_profile(PURE_WIN11_DEFAULT)

        for btn, active in ((self.default_btn, is_default), (self.pure_btn, is_pure)):
            if active:
                btn.remove_css_class("bo-secondary-btn")
                btn.add_css_class("bo-default-btn")
            else:
                btn.remove_css_class("bo-default-btn")
                btn.add_css_class("bo-secondary-btn")

    def _sync_ui_from_state(self) -> None:
        self._updating_ui = True
        self.power_switch.set_active(bool(self.state["enabled"]))
        self.boost_scale.set_value(float(self.state["boost_db"]))
        self.sub_scale.set_value(float(self.state["subbass_pct"]))
        self.wid_scale.set_value(float(self.state["width_pct"]))
        self.bass_scale.set_value(float(self.state["bass_db"]))
        self.clar_scale.set_value(float(self.state["clarity_db"]))
        self.mb_switch.set_active(bool(self.state.get("multiband", True)))

        self.boost_val_lbl.set_label(f"{float(self.state['boost_db']):+.1f} dB")
        self.sub_val_lbl.set_label(f"{float(self.state['subbass_pct']):.0f}%")
        self.wid_val_lbl.set_label(f"{float(self.state['width_pct']):.0f}%")
        self.bass_val_lbl.set_label(f"{float(self.state['bass_db']):+.1f} dB")
        self.clar_val_lbl.set_label(f"{float(self.state['clarity_db']):+.1f} dB")

        cur = self.state.get("preset", "music")
        for key, btn in self.preset_buttons.items():
            if key == cur:
                btn.add_css_class("bo-preset-active")
            else:
                btn.remove_css_class("bo-preset-active")

        self._update_mode_buttons()

        mb_txt = "ON" if self.state.get("multiband", True) else "OFF"
        mode_tag = (
            "Default B&O" if self._matches_profile(PRESET_DEFAULTS["music"])
            else "Windows 11 Pure" if self._matches_profile(PURE_WIN11_DEFAULT)
            else f"{cur.capitalize()}"
        )
        self.summary_lbl.set_label(
            f"{mode_tag}: Boost {float(self.state['boost_db']):+.1f} dB  •  "
            f"Sub-Bass {float(self.state['subbass_pct']):.0f}%  •  "
            f"Width {float(self.state['width_pct']):.0f}%  •  Multiband {mb_txt}"
        )
        self._updating_ui = False

    def _on_power_toggled(self, _sw: Gtk.Switch, active: bool) -> bool:
        if self._updating_ui:
            return False
        self.state["enabled"] = bool(active)
        self._apply_backend_async(restart_dsp=False)
        return False

    def _on_multiband_toggled(self, _sw: Gtk.Switch, active: bool) -> bool:
        if self._updating_ui:
            return False
        self.state["multiband"] = bool(active)
        self._sync_ui_from_state()
        self._apply_backend_async(restart_dsp=True)
        return False

    def _on_preset_clicked(self, _btn: Gtk.Button, preset: str) -> None:
        self.state.update(PRESET_DEFAULTS.get(preset, PRESET_DEFAULTS["music"]))
        self.state["enabled"] = True
        self._sync_ui_from_state()
        self._apply_backend_async(restart_dsp=True)

    def _on_default_bo_clicked(self, _btn: Gtk.Button) -> None:
        self.state.update(PRESET_DEFAULTS["music"])
        self.state["enabled"] = True
        self._sync_ui_from_state()
        self._apply_backend_async(restart_dsp=True)

    def _on_pure_win11_clicked(self, _btn: Gtk.Button) -> None:
        self.state.update(PURE_WIN11_DEFAULT)
        self.state["enabled"] = True
        self._sync_ui_from_state()
        self._apply_backend_async(restart_dsp=True)

    def _on_slider_changed(self, scale, key, lbl, fmt_fn, step_snap) -> None:
        val = round(scale.get_value() / step_snap) * step_snap
        lbl.set_label(fmt_fn(val))
        if self._updating_ui:
            return
        self.state[key] = round(val, 2)
        self._update_mode_buttons()
        mb_txt = "ON" if self.state.get("multiband", True) else "OFF"
        self.summary_lbl.set_label(
            f"Custom: Boost {float(self.state['boost_db']):+.1f} dB  •  "
            f"Sub-Bass {float(self.state['subbass_pct']):.0f}%  •  "
            f"Width {float(self.state['width_pct']):.0f}%  •  Multiband {mb_txt}"
        )
        if self._debounce_id is not None:
            GLib.source_remove(self._debounce_id)
        self._debounce_id = GLib.timeout_add(260, self._flush_slider_apply)

    def _flush_slider_apply(self) -> bool:
        self._debounce_id = None
        self._apply_backend_async(restart_dsp=True)
        return False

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
                            "--subbass",
                            str(snap["subbass_pct"]),
                            "--width",
                            str(snap["width_pct"]),
                            "--multiband",
                            "1" if snap.get("multiband", True) else "0",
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
