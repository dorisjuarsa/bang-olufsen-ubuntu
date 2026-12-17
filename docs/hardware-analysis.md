# Hardware & Windows Audio Stack Analysis

## 1. System Identification

- **Laptop:** HP Pavilion Aero Laptop 13-be2xxx
- **CPU:** AMD Ryzen 7 7735U (Rembrandt)
- **OS (Linux):** Ubuntu 24.04.5 LTS, Kernel `7.0.0-44-generic`
- **OS (Windows):** Windows 11 (dual-boot)
- **Audio Server (Ubuntu):** PipeWire `1.0.5` + WirePlumber

## 2. Linux Hardware Inspection (`Realtek ALC287`)

- **PCI Audio Controller:** `03:00.6` AMD Family 17h/19h HD Audio Controller `[1022:15e3]`, Subsystem `[103c:8bd6]`
- **Codec:** Realtek ALC287 (`Vendor Id: 0x10ec0287`, `Subsystem Id: 0x103c8bd6`, `Revision: 0x100002`)
- **External Smart Amp:** None detected on I2C or ACPI (`no CS35L41 / TAS2781 / MAX983xx`)
- **Speaker Pin:** `Node 0x14` (`Pin Default 0x90170110: [Fixed] Speaker at Int N/A`, `EAPD` enabled, Stereo DAC `Node 0x02`)
- **Headphone Pin:** `Node 0x21` (`Pin Default 0x03211020: [Jack] HP Out at Ext Left`, Stereo DAC `Node 0x03`)
- **Digital Mic:** AMD ACP6x (`snd_pci_acp6x`, `acp6x`)
- **PipeWire Sink:** `alsa_output.pci-0000_03_00.6.HiFi__hw_Generic_1__sink`
  - Speaker Port: `[Out] Speaker`
  - Headphone Port: `[Out] Headphones`

### Key Hardware Finding

In Windows `hdxacphpnb.inf`, `HDAUDIO\FUNC_01&VEN_10EC&DEV_0287&SUBSYS_103C8BD6` uses the standard `IntcAzAudModel` entry without model-specific codec verb workarounds. Therefore, **the internal speaker hardware is already fully active under Linux**, and virtually 100% of the perceived audio quality difference comes from the Windows DSP APO pipeline.

## 3. Windows 11 DSP Architecture (`Sound Research SEAPO64`)

Inspected read-only from `Windows\System32\DriverStore\FileRepository`:

| Package | Role |
| :--- | :--- |
| `hdxacphpnb.inf` | Base Realtek HDA driver (`RTKVHD64.sys`) |
| `hdx_hpext_sr_rtkgen4.inf` | Maps `SUBSYS_103C8BD6` -> `DeviceExtension_Install_OAPO_SR_MFX` |
| `realtekuapo2.inf` | Realtek UAPO2 (`RltkAPOU642.dll`) — SFX/OMFX |
| `seapo64.inf` | Sound Research APO (`SEAPO64.dll`) + DSP engine (`SEHDRA64.dll`, `SEHDHF64.dll`, `SECOMN64.dll`, `SEFSN64.dll`) |
| `seapo64ext.inf` | Model tuning archive: `SEAPODAT.HDAUDIO.FUNC_01-VEN_10EC-DEV_0287.zip` |
| `boaudiocontrolhsa.inf` | Bang & Olufsen Audio Control HSA UI bridge |

### Exact Tuning Profile (`114.Zurg LPAP`)

From `SSIDMAP.bin` and `114.Zurg LPAP.txt` inside `SEAPODAT.HDAUDIO.FUNC_01-VEN_10EC-DEV_0287.zip`:

- **Profile ID:** `114` (`0x72`), Product/Family: **`Zurg LPAP`**
- **Mapped Subsystem IDs:** `103C88E3`, `103C88E8`, `103C8916`, `103C8919`, `103C89FA`, `103C8A01`, **`103C8BD6`**, `103C8BD7`
- **Endpoint 0 (Internal Speakers):**
  - `114/0/EFX/AnyOutput/AnyContent/Preset.bin` (`Zurg Music 123120.srproject`, 6,628 bytes)
  - `114/0/EFX/AnyOutput/Movie/Preset.bin` (`Zurg Movie 123120.srproject`, 6,409 bytes)
  - `114/0/EFX/AnyOutput/Voice/Preset.bin` (`Zurg Voice 123120.srproject`, 6,409 bytes)
- **Endpoint 1 (Headphones):**
  - `Bypass iSST.srproject` (confirms HP B&O automatically bypasses speaker DSP on headphones)

### `SEHDRA64.dll` Exported C-API (14 Functions)

- `SEDSPAPI_CreateComponent`
- `SEDSPAPI_Initialize`
- `SEDSPAPI_SetIOFormat`
- `SEDSPAPI_SetInputGain`
- `SEDSPAPI_SetParameter`
- `SEDSPAPI_ReadWriteData`
- `SEDSPAPI_Process`
- `SEDSPAPI_Clear`
- `SEDSPAPI_DisposeComponent`
- `SEDSPAPI_Free`
- `SEDSPAPI_IsInputFormatSupported`
- `SEDSPAPI_IsOutputFormatSupported`
- `SEDSPAPI_OnIdle`
- `SEDSPAPI_Record`
