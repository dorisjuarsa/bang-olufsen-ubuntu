#!/usr/bin/env python3
"""Generate standalone PipeWire filter-chain config for Bang & Olufsen v1.1 DSP."""

from __future__ import annotations

import argparse
import json
import pathlib
import subprocess


REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
PROFILES_DIR = REPO_ROOT / "ubuntu" / "profiles"
LIMITER_SO = REPO_ROOT / "ubuntu" / "pipewire" / "bo_limiter.so"
CONFIG_DIR = pathlib.Path.home() / ".config" / "bang-olufsen-ubuntu"


def detect_internal_speaker_sink() -> str:
    """Detect the internal analog ALSA PipeWire sink name (e.g. ALC287)."""
    try:
        out = subprocess.check_output(["pactl", "list", "short", "sinks"], text=True)
    except Exception:
        return ""
    candidates = []
    for line in out.splitlines():
        parts = line.split("\t")
        if len(parts) < 2:
            continue
        name = parts[1].strip()
        if name.startswith("alsa_output.pci-") and "hdmi" not in name.lower():
            candidates.append(name)
    return candidates[0] if candidates else ""


def render_pipewire_conf(
    preset: str,
    target_sink: str,
    boost_db: float = 3.5,
    bass_db: float = 0.0,
    clarity_db: float = 0.0,
    subbass_pct: float = 35.0,
    width_pct: float = 115.0,
    multiband: bool = True,
) -> str:
    preset_dir = PROFILES_DIR / preset
    ir_wav = preset_dir / "ir_4ch.wav"
    profile_json = preset_dir / "profile.json"
    if not ir_wav.exists():
        raise FileNotFoundError(f"Profile IR not found: {ir_wav}")

    ceiling_db = -0.5
    release_ms = 65.0
    if profile_json.exists():
        meta = json.loads(profile_json.read_text())
        lim = meta.get("limiter", {})
        release_ms = float(lim.get("release_ms", 65.0))

    boost_db = max(-6.0, min(10.0, float(boost_db)))
    bass_db = max(-4.0, min(5.0, float(bass_db)))
    clarity_db = max(-4.0, min(5.0, float(clarity_db)))
    subbass_pct = max(0.0, min(100.0, float(subbass_pct)))
    width_pct = max(80.0, min(150.0, float(width_pct)))
    mb_val = 1.0 if multiband else 0.0

    use_plugins = LIMITER_SO.exists()
    nice_name = f"Bang & Olufsen Audio ({preset.capitalize()})"
    target_line = f'                target.object  = "{target_sink}"\n' if target_sink else ""

    if use_plugins:
        pre_sub_node = f"""                    {{
                        type   = ladspa
                        name   = subbass
                        plugin = "{LIMITER_SO}"
                        label  = bo_subbass
                        control = {{
                            "Sub-Bass Harmonics (%)" = {subbass_pct:.1f}
                        }}
                    }}"""
        pre_sub_links = """                    { output = "subbass:Out L" input = "copyL:In" }
                    { output = "subbass:Out R" input = "copyR:In" }"""
        inputs_line = '[ "subbass:In L" "subbass:In R" ]'
    else:
        pre_sub_node = ""
        pre_sub_links = ""
        inputs_line = '[ "copyL:In" "copyR:In" ]'

    tone_nodes = f"""                    {{
                        type  = builtin
                        label = bq_peaking
                        name  = bassL
                        control = {{ "Freq" = 240.0 "Q" = 0.85 "Gain" = {bass_db:.2f} }}
                    }}
                    {{
                        type  = builtin
                        label = bq_peaking
                        name  = bassR
                        control = {{ "Freq" = 240.0 "Q" = 0.85 "Gain" = {bass_db:.2f} }}
                    }}
                    {{
                        type  = builtin
                        label = bq_highshelf
                        name  = clarityL
                        control = {{ "Freq" = 7500.0 "Q" = 0.71 "Gain" = {clarity_db:.2f} }}
                    }}
                    {{
                        type  = builtin
                        label = bq_highshelf
                        name  = clarityR
                        control = {{ "Freq" = 7500.0 "Q" = 0.71 "Gain" = {clarity_db:.2f} }}
                    }}"""

    tone_links = """                    { output = "mixL:Out"     input = "bassL:In" }
                    { output = "mixR:Out"     input = "bassR:In" }
                    { output = "bassL:Out"    input = "clarityL:In" }
                    { output = "bassR:Out"    input = "clarityR:In" }"""

    if use_plugins:
        limiter_node = f"""                    {{
                        type   = ladspa
                        name   = limiter
                        plugin = "{LIMITER_SO}"
                        label  = bo_limiter
                        control = {{
                            "Boost (dB)"       = {boost_db:.2f}
                            "Ceiling (dB)"     = {ceiling_db:.2f}
                            "Release (ms)"     = {release_ms:.1f}
                            "Stereo Width (%)" = {width_pct:.1f}
                            "Multiband (0..1)" = {mb_val:.1f}
                        }}
                    }}"""
        limiter_links = """                    { output = "clarityL:Out" input = "limiter:In L" }
                    { output = "clarityR:Out" input = "limiter:In R" }"""
        outputs_line = '[ "limiter:Out L" "limiter:Out R" ]'
    else:
        limiter_node = ""
        limiter_links = ""
        outputs_line = '[ "clarityL:Out" "clarityR:Out" ]'

    return f"""# Auto-generated by bang-olufsen-ubuntu v1.1
# Preset: {preset} | Boost: {boost_db:+.1f} dB | SubBass: {subbass_pct:.0f}% | Width: {width_pct:.0f}% | MB: {int(mb_val)}

context.properties = {{
    log.level = 0
}}

context.spa-libs = {{
    audio.convert.* = audioconvert/libspa-audioconvert
    support.*       = support/libspa-support
}}

context.modules = [
    {{ name = libpipewire-module-rt
        flags = [ ifexists nofail ]
    }}
    {{ name = libpipewire-module-protocol-native }}
    {{ name = libpipewire-module-client-node }}
    {{ name = libpipewire-module-adapter }}

    {{ name = libpipewire-module-filter-chain
        args = {{
            node.description = "{nice_name}"
            media.name       = "{nice_name}"
            filter.graph = {{
                nodes = [
{pre_sub_node}
                    {{
                        type  = builtin
                        label = copy
                        name  = copyL
                    }}
                    {{
                        type  = builtin
                        label = copy
                        name  = copyR
                    }}
                    {{
                        type  = builtin
                        label = convolver
                        name  = convLL
                        config = {{
                            filename = "{ir_wav}"
                            channel  = 0
                        }}
                    }}
                    {{
                        type  = builtin
                        label = convolver
                        name  = convLR
                        config = {{
                            filename = "{ir_wav}"
                            channel  = 1
                        }}
                    }}
                    {{
                        type  = builtin
                        label = convolver
                        name  = convRL
                        config = {{
                            filename = "{ir_wav}"
                            channel  = 2
                        }}
                    }}
                    {{
                        type  = builtin
                        label = convolver
                        name  = convRR
                        config = {{
                            filename = "{ir_wav}"
                            channel  = 3
                        }}
                    }}
                    {{
                        type  = builtin
                        label = mixer
                        name  = mixL
                    }}
                    {{
                        type  = builtin
                        label = mixer
                        name  = mixR
                    }}
{tone_nodes}
{limiter_node}
                ]
                links = [
{pre_sub_links}
                    {{ output = "copyL:Out"   input = "convLL:In" }}
                    {{ output = "copyL:Out"   input = "convLR:In" }}
                    {{ output = "copyR:Out"   input = "convRL:In" }}
                    {{ output = "copyR:Out"   input = "convRR:In" }}
                    {{ output = "convLL:Out"  input = "mixL:In 1" }}
                    {{ output = "convRL:Out"  input = "mixL:In 2" }}
                    {{ output = "convRR:Out"  input = "mixR:In 1" }}
                    {{ output = "convLR:Out"  input = "mixR:In 2" }}
{tone_links}
{limiter_links}
                ]
                inputs  = {inputs_line}
                outputs = {outputs_line}
            }}
            capture.props = {{
                node.name        = "bang_olufsen_sink"
                node.description = "{nice_name}"
                media.class      = Audio/Sink
                audio.channels   = 2
                audio.position   = [ FL FR ]
                audio.rate       = 48000
                priority.session = 950
            }}
            playback.props = {{
                node.name        = "bang_olufsen_playback"
                node.description = "Bang & Olufsen DSP Output"
                node.passive     = true
                node.dont-reconnect = false
{target_line}                audio.channels   = 2
                audio.position   = [ FL FR ]
                audio.rate       = 48000
            }}
        }}
    }}
]
"""


def main() -> None:
    ap = argparse.ArgumentParser(description="Generate PipeWire filter-chain config for a B&O preset")
    ap.add_argument("--preset", default="music", help="Preset name (music, movie, voice)")
    ap.add_argument("--boost", type=float, default=3.5, help="Loudness boost in dB (0..10)")
    ap.add_argument("--bass", type=float, default=0.0, help="Bass fine-tune in dB (-4..+5)")
    ap.add_argument("--clarity", type=float, default=0.0, help="Clarity fine-tune in dB (-4..+5)")
    ap.add_argument("--subbass", type=float, default=35.0, help="Psychoacoustic Sub-Bass harmonics (0..100%)")
    ap.add_argument("--width", type=float, default=115.0, help="Mid/High Stereo Width (80..150%)")
    ap.add_argument("--multiband", type=int, default=1, help="3-Band Multiband Dynamics (1=on, 0=off)")
    ap.add_argument("--target-sink", default="", help="Override hardware ALSA sink name")
    ap.add_argument("--out", type=pathlib.Path, default=CONFIG_DIR / "active-filter.conf")
    args = ap.parse_args()

    target = args.target_sink or detect_internal_speaker_sink()
    conf = render_pipewire_conf(
        args.preset,
        target,
        args.boost,
        args.bass,
        args.clarity,
        args.subbass,
        args.width,
        bool(args.multiband),
    )
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(conf)
    print(
        f"[OK] Wrote PipeWire config ({args.preset}, boost={args.boost:+.1f}dB, "
        f"subbass={args.subbass:.0f}%, width={args.width:.0f}%, mb={args.multiband}) -> {args.out}"
    )


if __name__ == "__main__":
    main()
