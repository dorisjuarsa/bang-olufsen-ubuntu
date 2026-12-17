#!/usr/bin/env python3
"""Bang & Olufsen Auto-Switch Daemon for Ubuntu PipeWire.

Listens to PipeWire/PulseAudio events via `pactl subscribe` and automatically:
  - Activates `bang_olufsen_sink` when internal Speakers are active & enabled.
  - Bypasses DSP cleanly when Headphones (3.5mm) are plugged in or Bluetooth/USB/HDMI
    is selected as the default output.
  - Moves active playback streams seamlessly (never touching the DSP's own output stream).
"""

from __future__ import annotations

import json
import pathlib
import re
import signal
import subprocess
import sys
import time


CONFIG_DIR = pathlib.Path.home() / ".config" / "bang-olufsen-ubuntu"
STATE_FILE = CONFIG_DIR / "state.json"
BO_SINK_NAME = "bang_olufsen_sink"
BO_PLAYBACK_NODE = "bang_olufsen_playback"


def run_cmd(args: list[str]) -> str:
    try:
        return subprocess.check_output(args, text=True, stderr=subprocess.DEVNULL)
    except Exception:
        return ""


def load_state() -> dict:
    default = {"enabled": True, "preset": "music"}
    if not STATE_FILE.exists():
        return default
    try:
        data = json.loads(STATE_FILE.read_text())
        default.update(data)
    except Exception:
        pass
    return default


def parse_sinks() -> list[dict]:
    """Parse `pactl list sinks` into lightweight dicts."""
    raw = run_cmd(["pactl", "list", "sinks"])
    sinks = []
    cur = None
    for line in raw.splitlines():
        if line.startswith("Sink #"):
            if cur:
                sinks.append(cur)
            cur = {"index": line.split("#", 1)[1].strip(), "name": "", "active_port": "", "volume_pct": None}
            continue
        if cur is None:
            continue
        s = line.strip()
        if s.startswith("Name:"):
            cur["name"] = s.split(":", 1)[1].strip()
        elif s.startswith("Active Port:"):
            cur["active_port"] = s.split(":", 1)[1].strip()
        elif s.startswith("Volume:") and cur["volume_pct"] is None:
            m = re.search(r"(\d+)%", s)
            if m:
                cur["volume_pct"] = int(m.group(1))
    if cur:
        sinks.append(cur)
    return sinks


def find_internal_hw_sink(sinks: list[dict]) -> dict | None:
    for s in sinks:
        name = s["name"]
        if name.startswith("alsa_output.pci-") and "hdmi" not in name.lower():
            return s
    return None


def parse_sink_inputs() -> list[dict]:
    """Parse `pactl list sink-inputs` to safely move client streams."""
    raw = run_cmd(["pactl", "list", "sink-inputs"])
    inputs = []
    cur = None
    for line in raw.splitlines():
        if line.startswith("Sink Input #"):
            if cur:
                inputs.append(cur)
            cur = {"index": line.split("#", 1)[1].strip(), "sink": "", "node_name": "", "app_name": ""}
            continue
        if cur is None:
            continue
        s = line.strip()
        if s.startswith("Sink:"):
            cur["sink"] = s.split(":", 1)[1].strip()
        elif s.startswith("node.name ="):
            cur["node_name"] = s.split("=", 1)[1].strip().strip('"')
        elif s.startswith("application.name ="):
            cur["app_name"] = s.split("=", 1)[1].strip().strip('"')
    if cur:
        inputs.append(cur)
    return inputs


def move_client_streams(from_sink_idx: str, to_sink_name: str, hw_sink_name: str) -> None:
    for si in parse_sink_inputs():
        # NEVER move the DSP's own output stream into itself!
        if si["node_name"] == BO_PLAYBACK_NODE or "Bang & Olufsen" in si["app_name"]:
            # Always keep DSP playback pinned to hardware sink
            run_cmd(["pactl", "move-sink-input", si["index"], hw_sink_name])
            continue
        if si["sink"] == from_sink_idx:
            run_cmd(["pactl", "move-sink-input", si["index"], to_sink_name])


def reconcile(verbose: bool = False) -> None:
    state = load_state()
    enabled = bool(state.get("enabled", True))
    sinks = parse_sinks()
    hw_sink = find_internal_hw_sink(sinks)
    bo_sink = next((s for s in sinks if s["name"] == BO_SINK_NAME), None)

    if not hw_sink:
        return

    default_sink = run_cmd(["pactl", "get-default-sink"]).strip()
    hw_name = hw_sink["name"]
    port_lower = hw_sink["active_port"].lower()
    is_speaker_port = ("speaker" in port_lower) and ("headphone" not in port_lower)

    # Respect external outputs (Bluetooth, USB DAC, HDMI) — auto-bypass without hijacking!
    if default_sink and default_sink not in (hw_name, BO_SINK_NAME):
        if verbose:
            print(f"[bo-daemon] External sink active ({default_sink}) -> auto-bypass", flush=True)
        return

    want_bo = enabled and is_speaker_port and (bo_sink is not None)

    if want_bo:
        if default_sink != BO_SINK_NAME:
            # Preserve perceived loudness when switching from HW Speaker -> B&O sink
            hw_vol = hw_sink.get("volume_pct")
            if hw_vol is not None and hw_vol < 99:
                run_cmd(["pactl", "set-sink-volume", BO_SINK_NAME, f"{hw_vol}%"])
                run_cmd(["pactl", "set-sink-volume", hw_name, "100%"])
            run_cmd(["pactl", "set-default-sink", BO_SINK_NAME])
            move_client_streams(hw_sink["index"], BO_SINK_NAME, hw_name)
            if verbose:
                print(f"[bo-daemon] Speaker active -> ENGAGED {BO_SINK_NAME}", flush=True)
        else:
            # Ensure any new client stream directly hitting HW gets routed cleanly
            move_client_streams(hw_sink["index"], BO_SINK_NAME, hw_name)
    else:
        if default_sink == BO_SINK_NAME:
            # Only copy B&O volume back to HW if still on Speaker (manual OFF);
            # headphones keep their own WirePlumber saved port volume.
            if is_speaker_port and bo_sink and bo_sink.get("volume_pct") is not None:
                run_cmd(["pactl", "set-sink-volume", hw_name, f"{bo_sink['volume_pct']}%"])
            run_cmd(["pactl", "set-default-sink", hw_name])
            if bo_sink:
                move_client_streams(bo_sink["index"], hw_name, hw_name)
            if verbose:
                reason = "Headphones plugged" if not is_speaker_port else "DSP disabled"
                print(f"[bo-daemon] {reason} -> BYPASSED to {hw_name}", flush=True)


def main() -> None:
    once = "--once" in sys.argv
    verbose = "--verbose" in sys.argv or once

    if once:
        reconcile(verbose=True)
        return

    running = True

    def handle_sig(signum, _frame):
        nonlocal running
        if signum == signal.SIGHUP:
            reconcile(verbose=True)
        else:
            running = False

    signal.signal(signal.SIGHUP, handle_sig)
    signal.signal(signal.SIGTERM, handle_sig)
    signal.signal(signal.SIGINT, handle_sig)

    # Wait briefly at boot for PipeWire/WirePlumber & bo-dsp sink to settle
    for _ in range(15):
        sinks = parse_sinks()
        if find_internal_hw_sink(sinks):
            break
        time.sleep(0.5)

    reconcile(verbose=True)

    while running:
        proc = subprocess.Popen(
            ["pactl", "subscribe"],
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
        )
        last_run = 0.0
        try:
            assert proc.stdout is not None
            for line in proc.stdout:
                if not running:
                    break
                if any(k in line for k in ("on sink ", "on card ", "on server", "on sink-input")):
                    now = time.monotonic()
                    if now - last_run >= 0.25:
                        last_run = now
                        reconcile(verbose=True)
        finally:
            proc.terminate()
            try:
                proc.wait(timeout=2)
            except Exception:
                proc.kill()
        if running:
            time.sleep(1.0)


if __name__ == "__main__":
    main()
