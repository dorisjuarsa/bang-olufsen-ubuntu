#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CONFIG_DIR="$HOME/.config/bang-olufsen-ubuntu"
SYSTEMD_DIR="$HOME/.config/systemd/user"
LOCAL_BIN="$HOME/.local/bin"
APP_DIR="$HOME/.local/share/applications"
ICON_DIR="$HOME/.local/share/icons/hicolor/scalable/apps"

echo "============================================================"
echo "  Installing Bang & Olufsen Audio DSP + GUI for Ubuntu      "
echo "============================================================"

# 1. Compile Loudness Boost + Protective Stereo Peak Limiter (LADSPA plugin)
echo "[1/6] Compiling bo_limiter.so (Loudness Boost + Stereo Peak Limiter)..."
gcc -O2 -shared -fPIC "$SCRIPT_DIR/pipewire/bo_limiter.c" -lm -o "$SCRIPT_DIR/pipewire/bo_limiter.so"

# 2. Ensure executable bits
chmod +x \
  "$SCRIPT_DIR/analyzer/parse_preset.py" \
  "$SCRIPT_DIR/analyzer/build_profile.py" \
  "$SCRIPT_DIR/pipewire/render_config.py" \
  "$SCRIPT_DIR/daemon/bo_daemon.py" \
  "$SCRIPT_DIR/ui/bo_control.py" \
  "$SCRIPT_DIR/bin/bo-audio"

# 3. Initialize/upgrade state.json & generate PipeWire filter-chain config
echo "[2/6] Generating PipeWire filter-chain configuration..."
mkdir -p "$CONFIG_DIR" "$SYSTEMD_DIR" "$LOCAL_BIN" "$APP_DIR" "$ICON_DIR"
python3 - <<PY
import json, pathlib
p = pathlib.Path("$CONFIG_DIR/state.json")
st = {
    "enabled": True,
    "preset": "music",
    "boost_db": 3.5,
    "bass_db": 0.0,
    "clarity_db": 0.0,
    "subbass_pct": 35.0,
    "width_pct": 115.0,
    "multiband": True,
}
if p.exists():
    try:
        st.update(json.loads(p.read_text()))
    except Exception:
        pass
p.write_text(json.dumps(st, indent=2) + "\n")
PY

read -r PRESET BOOST BASS CLARITY SUBBASS WIDTH MB < <(python3 -c "
import json, pathlib
st = json.loads(pathlib.Path('$CONFIG_DIR/state.json').read_text())
print(
    st.get('preset','music'),
    st.get('boost_db',3.5),
    st.get('bass_db',0.0),
    st.get('clarity_db',0.0),
    st.get('subbass_pct',35.0),
    st.get('width_pct',115.0),
    1 if st.get('multiband',True) else 0,
)
")
python3 "$SCRIPT_DIR/pipewire/render_config.py" \
  --preset "$PRESET" --boost "$BOOST" --bass "$BASS" --clarity "$CLARITY" \
  --subbass "$SUBBASS" --width "$WIDTH" --multiband "$MB"

# 4. Install systemd --user services (auto-start on every reboot!)
echo "[3/6] Installing systemd user services (auto-start on reboot)..."
cat > "$SYSTEMD_DIR/bo-dsp.service" <<EOF
[Unit]
Description=Bang & Olufsen PipeWire True-Stereo DSP Engine
After=pipewire.service wireplumber.service
Wants=pipewire.service wireplumber.service

[Service]
Type=simple
ExecStart=/usr/bin/pipewire -c %h/.config/bang-olufsen-ubuntu/active-filter.conf
Restart=on-failure
RestartSec=2

[Install]
WantedBy=default.target
EOF

cat > "$SYSTEMD_DIR/bo-daemon.service" <<EOF
[Unit]
Description=Bang & Olufsen Auto-Switch Daemon (Speaker ON / Headphone & BT Bypass)
After=bo-dsp.service wireplumber.service
Wants=bo-dsp.service

[Service]
Type=simple
ExecStart=/usr/bin/python3 $SCRIPT_DIR/daemon/bo_daemon.py
Restart=on-failure
RestartSec=2

[Install]
WantedBy=default.target
EOF

# 5. Install CLI + Desktop App Launcher & Icon
echo "[4/6] Installing CLI (bo-audio) and Desktop App Launcher..."
ln -sf "$SCRIPT_DIR/bin/bo-audio" "$LOCAL_BIN/bo-audio"
cp "$SCRIPT_DIR/ui/bo-audio-control.svg" "$ICON_DIR/bo-audio-control.svg"

cat > "$APP_DIR/bo-audio-control.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=Bang & Olufsen Audio
GenericName=Audio DSP Control
Comment=HP Bang & Olufsen True-Stereo DSP, Loudness Boost & Tone Control
Exec=/usr/bin/python3 $SCRIPT_DIR/ui/bo_control.py
Icon=bo-audio-control
Terminal=false
Categories=AudioVideo;Audio;Settings;
Keywords=bang;olufsen;audio;dsp;equalizer;sound;speaker;
StartupWMClass=io.github.bang_olufsen_ubuntu.Control
EOF

update-desktop-database "$APP_DIR" 2>/dev/null || true

# 6. Reload systemd, restart services with new Loudness Boost engine!
echo "[5/6] Starting/restarting background services..."
systemctl --user daemon-reload
systemctl --user enable bo-dsp.service bo-daemon.service
systemctl --user restart bo-dsp.service
sleep 0.5
systemctl --user restart bo-daemon.service
sleep 0.4

echo "[6/6] Live verification:"
"$LOCAL_BIN/bo-audio" status
echo ""
echo "[DONE] Siap! Buka aplikasi 'Bang & Olufsen Audio' dari menu Ubuntu atau ketik: bo-audio gui"
