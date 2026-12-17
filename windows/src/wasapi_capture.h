#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmreg.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <propsys.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace bo {

inline std::string wide_to_utf8(const wchar_t* wstr) {
    if (!wstr || !*wstr) return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return "";
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, &out[0], len, nullptr, nullptr);
    return out;
}

inline std::wstring utf8_to_wide(const std::string& str) {
    if (str.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, nullptr, 0);
    if (len <= 1) return L"";
    std::wstring out(static_cast<size_t>(len - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, &out[0], len);
    return out;
}

inline std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out;
}

struct ApoEntry {
    std::string role;   // e.g. SFX, MFX, EFX, OffloadSFX, OffloadMFX, PreMix, PostMix
    std::string clsid;  // {XXXXXXXX-...}
};

struct EndpointInfo {
    std::string id;
    std::string friendly_name;
    std::string device_desc;
    uint32_t mix_sample_rate = 48000;
    uint16_t mix_channels = 2;
    float master_volume_scalar = 1.0f;
    float master_volume_db = 0.0f;
    bool muted = false;
    bool disable_enhancements = false;
    std::vector<ApoEntry> apos;
    std::vector<std::pair<std::string, std::string>> fx_raw_values;
};

inline std::string read_reg_string(HKEY root, const wchar_t* subkey, const wchar_t* value) {
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &hkey) != ERROR_SUCCESS) return "";
    DWORD type = 0, size = 0;
    std::string result;
    if (RegQueryValueExW(hkey, value, nullptr, &type, nullptr, &size) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) && size >= 2) {
        std::wstring buf(size / sizeof(wchar_t), L'\0');
        if (RegQueryValueExW(hkey, value, nullptr, &type,
                             reinterpret_cast<BYTE*>(&buf[0]), &size) == ERROR_SUCCESS) {
            result = wide_to_utf8(buf.c_str());
        }
    }
    RegCloseKey(hkey);
    return result;
}

// Extracts the GUID part from an MMDevice ID like "{0.0.0.00000000}.{GUID}"
inline std::wstring extract_endpoint_guid(const std::wstring& dev_id) {
    size_t pos = dev_id.rfind(L".{");
    if (pos != std::wstring::npos) return dev_id.substr(pos + 1);
    return dev_id;
}

inline void read_endpoint_fx_registry(const std::wstring& dev_id, EndpointInfo& info) {
    std::wstring guid = extract_endpoint_guid(dev_id);
    std::wstring reg_path =
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Render\\" + guid +
        L"\\FxProperties";

    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, reg_path.c_str(), 0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return;
    }

    auto role_from_key = [](const std::string& k) -> std::string {
        // {D04E05A6-594B-4FB6-A80D-01AF5EED7D1D},N
        std::string up = k;
        for (char& c : up) c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
        if (up.find("D04E05A6-594B-4FB6-A80D-01AF5EED7D1D") == std::string::npos) return "";
        size_t comma = up.rfind(',');
        if (comma == std::string::npos) return "";
        int pid = atoi(up.c_str() + comma + 1);
        switch (pid) {
            case 1: return "PreMix_LFX";
            case 2: return "PostMix_GFX";
            case 5: return "SFX";
            case 6: return "MFX";
            case 7: return "EFX";
            case 11: return "Offload_SFX";
            case 12: return "Offload_MFX";
            case 13: return "Composite_SFX";
            case 14: return "Composite_MFX";
            case 15: return "Composite_EFX";
            case 19: return "Composite_Offload_SFX";
            case 20: return "Composite_Offload_MFX";
            default: return "";
        }
    };

    DWORD index = 0;
    wchar_t val_name[512];
    BYTE data[4096];
    while (true) {
        DWORD name_len = 512;
        DWORD data_len = sizeof(data);
        DWORD type = 0;
        LONG rc = RegEnumValueW(hkey, index++, val_name, &name_len, nullptr, &type, data, &data_len);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) continue;

        std::string key_utf8 = wide_to_utf8(val_name);
        std::string role = role_from_key(key_utf8);

        if (type == REG_SZ || type == REG_EXPAND_SZ) {
            std::string val = wide_to_utf8(reinterpret_cast<const wchar_t*>(data));
            info.fx_raw_values.push_back({key_utf8, val});
            if (!role.empty() && val.size() >= 38 && val[0] == '{') {
                info.apos.push_back({role, val});
            }
        } else if (type == REG_MULTI_SZ) {
            const wchar_t* p = reinterpret_cast<const wchar_t*>(data);
            const wchar_t* end = reinterpret_cast<const wchar_t*>(data + data_len);
            std::string joined;
            while (p < end && *p) {
                std::string item = wide_to_utf8(p);
                if (!joined.empty()) joined += "; ";
                joined += item;
                if (!role.empty() && item.size() >= 38 && item[0] == '{') {
                    info.apos.push_back({role, item});
                }
                p += wcslen(p) + 1;
            }
            info.fx_raw_values.push_back({key_utf8, joined});
        } else if (type == REG_DWORD && data_len >= 4) {
            DWORD dv = *reinterpret_cast<const DWORD*>(data);
            info.fx_raw_values.push_back({key_utf8, std::to_string(dv)});
            // PKEY_AudioEndpoint_Disable_SysFx = {1DA5D803-D492-4EDD-8C23-E0C0FFEE7F0E},5
            std::string up = key_utf8;
            for (char& c : up) c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
            if (up.find("1DA5D803-D492-4EDD-8C23-E0C0FFEE7F0E") != std::string::npos &&
                up.rfind(",5") != std::string::npos) {
                info.disable_enhancements = (dv != 0);
            }
        }
    }
    RegCloseKey(hkey);
}

inline bool get_default_render_endpoint(IMMDevice** out_device, EndpointInfo& info) {
    IMMDeviceEnumerator* enumerator = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator),
                                  reinterpret_cast<void**>(&enumerator));
    if (FAILED(hr) || !enumerator) return false;

    IMMDevice* dev = nullptr;
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
    enumerator->Release();
    if (FAILED(hr) || !dev) return false;

    LPWSTR wid = nullptr;
    if (SUCCEEDED(dev->GetId(&wid)) && wid) {
        info.id = wide_to_utf8(wid);
        read_endpoint_fx_registry(wid, info);
        CoTaskMemFree(wid);
    }

    IPropertyStore* store = nullptr;
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &store)) && store) {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR) {
            info.friendly_name = wide_to_utf8(pv.pwszVal);
        }
        PropVariantClear(&pv);

        PropVariantInit(&pv);
        if (SUCCEEDED(store->GetValue(PKEY_Device_DeviceDesc, &pv)) && pv.vt == VT_LPWSTR) {
            info.device_desc = wide_to_utf8(pv.pwszVal);
        }
        PropVariantClear(&pv);
        store->Release();
    }

    IAudioEndpointVolume* epv = nullptr;
    if (SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(&epv))) && epv) {
        epv->GetMasterVolumeLevelScalar(&info.master_volume_scalar);
        epv->GetMasterVolumeLevel(&info.master_volume_db);
        BOOL m = FALSE;
        epv->GetMute(&m);
        info.muted = (m != FALSE);
        epv->Release();
    }

    IAudioClient* ac = nullptr;
    if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(&ac))) && ac) {
        WAVEFORMATEX* wfx = nullptr;
        if (SUCCEEDED(ac->GetMixFormat(&wfx)) && wfx) {
            info.mix_sample_rate = wfx->nSamplesPerSec;
            info.mix_channels = wfx->nChannels;
            CoTaskMemFree(wfx);
        }
        ac->Release();
    }

    *out_device = dev;
    return true;
}

struct LoopbackResult {
    bool ok = false;
    std::string error;
    uint32_t sample_rate = 48000;
    uint16_t channels = 2;
    std::vector<float> captured;
    double input_rms_db = -120.0;
    double output_rms_db = -120.0;
    double spectral_diff_hint = 0.0;

    // Optional simultaneous built-in microphone recording (acoustic A/B backup)
    bool mic_ok = false;
    uint32_t mic_sample_rate = 48000;
    uint16_t mic_channels = 2;
    std::vector<float> mic_captured;
};

inline double compute_rms_db(const std::vector<float>& buf) {
    if (buf.empty()) return -120.0;
    double sum = 0.0;
    for (float s : buf) sum += static_cast<double>(s) * static_cast<double>(s);
    double rms = std::sqrt(sum / static_cast<double>(buf.size()));
    return (rms > 1e-12) ? (20.0 * std::log10(rms)) : -120.0;
}

// Plays stereo float32 test_signal through WASAPI shared render while simultaneously
// recording the Windows mixer loopback output (and optionally the default microphone
// as an acoustic A/B transfer-function backup).
inline LoopbackResult run_wasapi_loopback_capture(IMMDevice* dev,
                                                  const std::vector<float>& test_stereo,
                                                  uint32_t expected_sr,
                                                  bool also_record_mic = false) {
    LoopbackResult res;
    res.input_rms_db = compute_rms_db(test_stereo);

    IAudioClient* render_client_ac = nullptr;
    IAudioClient* cap_client_ac = nullptr;
    HRESULT hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                               reinterpret_cast<void**>(&render_client_ac));
    if (FAILED(hr)) {
        res.error = "Activate render IAudioClient failed";
        return res;
    }
    hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                       reinterpret_cast<void**>(&cap_client_ac));
    if (FAILED(hr)) {
        render_client_ac->Release();
        res.error = "Activate capture IAudioClient failed";
        return res;
    }

    WAVEFORMATEX* mix_fmt = nullptr;
    hr = render_client_ac->GetMixFormat(&mix_fmt);
    if (FAILED(hr) || !mix_fmt) {
        render_client_ac->Release();
        cap_client_ac->Release();
        res.error = "GetMixFormat failed";
        return res;
    }

    res.sample_rate = mix_fmt->nSamplesPerSec;
    res.channels = mix_fmt->nChannels;
    if (res.sample_rate != expected_sr) {
        std::cerr << "[WARN] Mix sample rate is " << res.sample_rate
                  << " Hz (generated signal is " << expected_sr << " Hz)\n";
    }

    const REFERENCE_TIME buf_dur = 2000000;  // 200 ms
    hr = render_client_ac->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, buf_dur, 0, mix_fmt, nullptr);
    if (FAILED(hr)) {
        CoTaskMemFree(mix_fmt);
        render_client_ac->Release();
        cap_client_ac->Release();
        res.error = "Render Initialize failed";
        return res;
    }

    hr = cap_client_ac->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                                   buf_dur, 0, mix_fmt, nullptr);
    if (FAILED(hr)) {
        CoTaskMemFree(mix_fmt);
        render_client_ac->Release();
        cap_client_ac->Release();
        res.error = "Loopback Initialize failed";
        return res;
    }

    IAudioRenderClient* render_svc = nullptr;
    IAudioCaptureClient* cap_svc = nullptr;
    render_client_ac->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&render_svc));
    cap_client_ac->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&cap_svc));

    UINT32 render_buf_frames = 0;
    render_client_ac->GetBufferSize(&render_buf_frames);

    const uint16_t ch = mix_fmt->nChannels;
    const bool is_float =
        (mix_fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) ||
        (mix_fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
         memcmp(&reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix_fmt)->SubFormat,
                &KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, sizeof(GUID)) == 0);

    if (!is_float || ch < 2) {
        res.error = "Unsupported mix format (expected float32 >=2ch)";
        if (render_svc) render_svc->Release();
        if (cap_svc) cap_svc->Release();
        CoTaskMemFree(mix_fmt);
        render_client_ac->Release();
        cap_client_ac->Release();
        return res;
    }

    std::atomic<bool> stop_capture{false};
    res.captured.reserve(test_stereo.size() + static_cast<size_t>(res.sample_rate) * 2);

    // Optional parallel microphone capture (acoustic A/B backup, zero extra time)
    std::thread mic_thread;
    if (also_record_mic) {
        mic_thread = std::thread([&]() {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            IMMDeviceEnumerator* mic_enum = nullptr;
            if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                           __uuidof(IMMDeviceEnumerator),
                                           reinterpret_cast<void**>(&mic_enum))) && mic_enum) {
                IMMDevice* mic_dev = nullptr;
                if (SUCCEEDED(mic_enum->GetDefaultAudioEndpoint(eCapture, eConsole, &mic_dev)) && mic_dev) {
                    IAudioClient* mic_ac = nullptr;
                    if (SUCCEEDED(mic_dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                                    reinterpret_cast<void**>(&mic_ac))) && mic_ac) {
                        WAVEFORMATEX* mic_fmt = nullptr;
                        if (SUCCEEDED(mic_ac->GetMixFormat(&mic_fmt)) && mic_fmt) {
                            const bool mic_float =
                                (mic_fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) ||
                                (mic_fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                                 memcmp(&reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mic_fmt)->SubFormat,
                                        &KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, sizeof(GUID)) == 0);
                            if (mic_float &&
                                SUCCEEDED(mic_ac->Initialize(AUDCLNT_SHAREMODE_SHARED, 0,
                                                             buf_dur, 0, mic_fmt, nullptr))) {
                                IAudioCaptureClient* mic_cap = nullptr;
                                if (SUCCEEDED(mic_ac->GetService(__uuidof(IAudioCaptureClient),
                                                                 reinterpret_cast<void**>(&mic_cap))) && mic_cap) {
                                    res.mic_sample_rate = mic_fmt->nSamplesPerSec;
                                    res.mic_channels = std::min<uint16_t>(mic_fmt->nChannels, 2);
                                    const uint16_t mch = mic_fmt->nChannels;
                                    mic_ac->Start();
                                    while (!stop_capture.load(std::memory_order_relaxed)) {
                                        UINT32 pkt = 0;
                                        if (FAILED(mic_cap->GetNextPacketSize(&pkt))) break;
                                        if (pkt == 0) {
                                            Sleep(3);
                                            continue;
                                        }
                                        while (pkt > 0) {
                                            BYTE* mdata = nullptr;
                                            UINT32 mframes = 0;
                                            DWORD mflags = 0;
                                            if (FAILED(mic_cap->GetBuffer(&mdata, &mframes, &mflags, nullptr, nullptr))) break;
                                            const float* fm = reinterpret_cast<const float*>(mdata);
                                            size_t old_sz = res.mic_captured.size();
                                            res.mic_captured.resize(old_sz + static_cast<size_t>(mframes) * res.mic_channels);
                                            if (mflags & AUDCLNT_BUFFERFLAGS_SILENT) {
                                                std::fill(res.mic_captured.begin() + old_sz, res.mic_captured.end(), 0.0f);
                                            } else {
                                                for (UINT32 i = 0; i < mframes; ++i) {
                                                    for (uint16_t c = 0; c < res.mic_channels; ++c) {
                                                        res.mic_captured[old_sz + i * res.mic_channels + c] = fm[i * mch + c];
                                                    }
                                                }
                                            }
                                            mic_cap->ReleaseBuffer(mframes);
                                            if (FAILED(mic_cap->GetNextPacketSize(&pkt))) break;
                                        }
                                    }
                                    mic_ac->Stop();
                                    mic_cap->Release();
                                    res.mic_ok = !res.mic_captured.empty();
                                }
                            }
                            CoTaskMemFree(mic_fmt);
                        }
                        mic_ac->Release();
                    }
                    mic_dev->Release();
                }
                mic_enum->Release();
            }
            CoUninitialize();
        });
    }

    // Start capture thread slightly before playback
    cap_client_ac->Start();
    std::thread cap_thread([&]() {
        while (!stop_capture.load(std::memory_order_relaxed)) {
            UINT32 pkt_len = 0;
            if (FAILED(cap_svc->GetNextPacketSize(&pkt_len))) break;
            if (pkt_len == 0) {
                Sleep(3);
                continue;
            }
            while (pkt_len > 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                if (FAILED(cap_svc->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
                const float* fdata = reinterpret_cast<const float*>(data);
                size_t old_sz = res.captured.size();
                res.captured.resize(old_sz + static_cast<size_t>(frames) * 2);
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                    std::fill(res.captured.begin() + old_sz, res.captured.end(), 0.0f);
                } else {
                    for (UINT32 i = 0; i < frames; ++i) {
                        res.captured[old_sz + i * 2 + 0] = fdata[i * ch + 0];
                        res.captured[old_sz + i * 2 + 1] = fdata[i * ch + 1];
                    }
                }
                cap_svc->ReleaseBuffer(frames);
                if (FAILED(cap_svc->GetNextPacketSize(&pkt_len))) break;
            }
        }
    });

    Sleep(100);  // Pre-roll capture

    // Render playback loop
    const size_t total_frames = test_stereo.size() / 2;
    size_t played = 0;
    render_client_ac->Start();

    while (played < total_frames) {
        UINT32 padding = 0;
        if (FAILED(render_client_ac->GetCurrentPadding(&padding))) break;
        UINT32 avail = render_buf_frames - padding;
        if (avail == 0) {
            Sleep(5);
            continue;
        }
        UINT32 to_write = static_cast<UINT32>(std::min<size_t>(avail, total_frames - played));
        BYTE* dst = nullptr;
        if (SUCCEEDED(render_svc->GetBuffer(to_write, &dst)) && dst) {
            float* fdst = reinterpret_cast<float*>(dst);
            for (UINT32 i = 0; i < to_write; ++i) {
                float L = test_stereo[(played + i) * 2 + 0];
                float R = test_stereo[(played + i) * 2 + 1];
                fdst[i * ch + 0] = L;
                fdst[i * ch + 1] = R;
                for (uint16_t c = 2; c < ch; ++c) fdst[i * ch + c] = 0.0f;
            }
            render_svc->ReleaseBuffer(to_write, 0);
            played += to_write;
        } else {
            Sleep(5);
        }
    }

    // Wait for audio pipeline + DSP tail to flush cleanly
    Sleep(450);
    render_client_ac->Stop();
    stop_capture.store(true, std::memory_order_relaxed);
    cap_thread.join();
    if (mic_thread.joinable()) mic_thread.join();
    cap_client_ac->Stop();

    render_svc->Release();
    cap_svc->Release();
    CoTaskMemFree(mix_fmt);
    render_client_ac->Release();
    cap_client_ac->Release();

    res.channels = 2;
    res.output_rms_db = compute_rms_db(res.captured);
    res.ok = !res.captured.empty();
    return res;
}

}  // namespace bo
