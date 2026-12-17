# bang-olufsen-ubuntu

Reverse-engineered **Bang & Olufsen** True-Stereo Audio DSP pipeline for **Ubuntu 24.04 (PipeWire)** — bringing Windows 11's speaker clarity, warmth, and stereo soundstage to Linux with **auto-start on reboot**, **automatic headphone/Bluetooth bypass**, **Loudness Boost**, **CLI**, and a native **GTK4/Libadwaita GUI**.

> **Out-of-the-box hardware profile:** HP Pavilion Aero Laptop 13-be2xxx (`Realtek ALC287`, `SUBSYS_103C8BD6`, Sound Research `SEAPO64` / `114.Zurg LPAP`), measured directly from Windows 11 with **`-38.93 dB` (`LL/RR`)** and **`-46.72 dB` (`LR/RL`)** true-stereo reconstruction accuracy.
>
> **Works on other laptops too:** The included `windows/` one-click profiler (`BO-Profiler.exe`) generically captures Windows 10/11 audio DSPs (HP B&O, Dolby, DTS, Waves, Nahimic, Realtek APO) so you can generate your own PipeWire profile.

---

## Features

- **Exact 2×2 True-Stereo Convolver (`ir_LL`, `ir_LR`, `ir_RL`, `ir_RR`):** Preserves both frequency response and stereo widening / crosstalk cancellation (`5.33 ms` linear-phase FIR latency, `~4.3 MB` RAM footprint).
- **Loudness & Volume Boost (`0` to `+10 dB`):** Zero-dependency C LADSPA stereo-linked soft-knee peak limiter (`bo_limiter.c`) so small laptop speakers play louder and fuller without clipping.
- **Auto-Start Backend (`systemd --user`):** Runs silently in PipeWire on every reboot — closing the GUI never stops the audio DSP.
- **Smart Auto-Bypass Daemon:** Automatically engages on **Internal Speakers** and cleanly bypasses when **3.5mm Headphones** or **Bluetooth / USB / HDMI** audio are connected.
- **Native GTK4 + Libadwaita Desktop App & CLI (`bo-audio`):** Instant ON/OFF A/B toggle, preset switching (`music`, `movie`, `voice`), Loudness Boost, Bass Warmth (`240 Hz`), and Crystal Clarity (`7.5 kHz`).

---

## Repository Structure

```text
.
├── docs/
│   └── hardware-analysis.md       # Realtek ALC287 + Sound Research SEAPO64 findings
├── windows/                       # [1] One-click Windows 11 DSP Profiler (BO-Profiler.exe)
│   ├── src/                       # Win32 C++ (WASAPI Loopback + COM APO probe + Mic backup)
│   └── build.sh                   # Cross-compile standalone Win64 .exe from Ubuntu
└── ubuntu/                        # [2] Ubuntu 24.04 PipeWire DSP, Daemon, CLI & GTK4 GUI
    ├── analyzer/                  # Decode Preset.bin & build 4-ch True-Stereo IR profiles
    ├── profiles/                  # Ready-to-use PipeWire profiles (music, movie, voice)
    ├── pipewire/                  # Stereo peak limiter (bo_limiter.c) & filter-chain generator
    ├── daemon/                    # Auto-switch daemon (Speaker ON <-> Headphone/BT BYPASS)
    ├── ui/                        # Native GTK4 + Libadwaita GUI & SVG icon
    ├── bin/bo-audio               # CLI control tool
    └── install.sh                 # One-step Ubuntu installer + systemd auto-start setup
```

---

## Quick Start (Ubuntu 24.04)

```bash
git clone git@github.com:dorisjuarsa/bang-olufsen-ubuntu.git
cd bang-olufsen-ubuntu
./ubuntu/install.sh
```

That's it! The PipeWire True-Stereo DSP and auto-switch daemon are immediately active and enabled on every reboot.

### GUI & CLI Usage

- **Desktop App:** Search **`Bang & Olufsen Audio`** in Ubuntu's application menu, or run:
  ```bash
  bo-audio gui
  ```
- **CLI Commands:**
  ```bash
  bo-audio status           # Check DSP status, active preset & audio routing
  bo-audio toggle           # Instant ON/OFF A/B listening comparison
  bo-audio preset music     # Exact Windows 11 Bang & Olufsen Music profile
  bo-audio preset movie     # Cinema warmth & wider stereo
  bo-audio preset voice     # Focused vocal clarity for calls/podcasts
  bo-audio boost 5          # Set Loudness Boost (0..10 dB, default 3.5 dB)
  bo-audio bass 1.5         # Fine-tune Bass Warmth (-4..+5 dB)
  bo-audio clarity 1.0      # Fine-tune Crystal Clarity (-4..+5 dB)
  bo-audio reset            # Reset Boost/Bass/Clarity to defaults
  ```

---

## Profiling Another Windows 11 Laptop (Optional)

1. Cross-compile `BO-Profiler.exe` from Ubuntu:
   ```bash
   sudo apt install -y g++-mingw-w64-x86-64
   ./windows/build.sh
   ```
2. Copy `windows/dist/BO-Profiler.exe` to Windows 11 and double-click it with internal speakers active (~10 seconds per preset).
3. Copy the generated `BO-Capture-YYYYMMDD-HHMMSS/` folder back to Ubuntu and import it:
   ```bash
   bo-audio import /path/to/BO-Capture-YYYYMMDD-HHMMSS
   ```

---

## Disclaimer

This is an independent open-source community project and is not affiliated with HP Inc., Bang & Olufsen, or Sound Research. No proprietary Windows binaries or copyrighted driver files are distributed in this repository.
