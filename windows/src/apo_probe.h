#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <propsys.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace bo {

// Helper to build a real in-memory IPropertyStore populated from the endpoint's
// Registry FxProperties key so APOInitSystemEffects2 receives authentic keys.
inline IPropertyStore* create_fx_property_store_from_registry(const std::wstring& dev_id) {
    IPropertyStore* mem_store = nullptr;
    if (FAILED(PSCreateMemoryPropertyStore(__uuidof(IPropertyStore),
                                           reinterpret_cast<void**>(&mem_store))) || !mem_store) {
        return nullptr;
    }

    size_t pos = dev_id.rfind(L".{");
    std::wstring guid = (pos != std::wstring::npos) ? dev_id.substr(pos + 1) : dev_id;
    std::wstring reg_path =
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Render\\" + guid +
        L"\\FxProperties";

    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, reg_path.c_str(), 0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return mem_store;
    }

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

        // Parse "{GUID},PID" into PROPERTYKEY
        std::wstring wname(val_name);
        size_t comma = wname.rfind(L',');
        if (comma == std::wstring::npos) continue;
        std::wstring fmtid_str = wname.substr(0, comma);
        PROPERTYKEY pkey{};
        if (FAILED(CLSIDFromString(fmtid_str.c_str(), &pkey.fmtid))) continue;
        pkey.pid = static_cast<DWORD>(_wtoi(wname.c_str() + comma + 1));

        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (type == REG_DWORD && data_len >= 4) {
            pv.vt = VT_UI4;
            pv.ulVal = *reinterpret_cast<const DWORD*>(data);
            mem_store->SetValue(pkey, pv);
        } else if (type == REG_SZ || type == REG_EXPAND_SZ) {
            const wchar_t* s = reinterpret_cast<const wchar_t*>(data);
            size_t len = wcslen(s) + 1;
            pv.vt = VT_LPWSTR;
            pv.pwszVal = static_cast<LPWSTR>(CoTaskMemAlloc(len * sizeof(wchar_t)));
            if (pv.pwszVal) {
                std::memcpy(pv.pwszVal, s, len * sizeof(wchar_t));
                mem_store->SetValue(pkey, pv);
            }
        }
        PropVariantClear(&pv);
    }
    RegCloseKey(hkey);
    return mem_store;
}

// Minimal self-contained definitions for Windows Audio Processing Object (APO)
// COM interfaces so mingw-w64 compiles cleanly without proprietary WDK headers.
// Layouts match official Microsoft SDK audioenginebaseapo.h / audiomediatype.h.

using HNSTIME = LONGLONG;

enum AUDIO_FLOW_TYPE {
    AUDIO_FLOW_PULL = 0,
    AUDIO_FLOW_PUSH = 1
};

enum APO_BUFFER_FLAGS {
    BUFFER_INVALID = 0,
    BUFFER_VALID = 1,
    BUFFER_SILENT = 2
};

enum APO_CONNECTION_BUFFER_TYPE {
    APO_CONNECTION_BUFFER_TYPE_ALLOCATED = 0,
    APO_CONNECTION_BUFFER_TYPE_EXTERNAL = 1,
    APO_CONNECTION_BUFFER_TYPE_DEPENDANT = 2
};

struct UNCOMPRESSED_AUDIO_FORMAT {
    GUID guidFormatType;
    DWORD dwSamplesPerFrame;
    DWORD dwBytesPerSampleContainer;
    DWORD dwValidBitsPerSample;
    FLOAT fFramesPerSecond;
    DWORD dwChannelMask;
};

// IID_IAudioMediaType = {4E997F73-B71F-4798-873B-ED7DFCF15B4D}
static const GUID kIID_IAudioMediaType = {
    0x4E997F73, 0xB71F, 0x4798, {0x87, 0x3B, 0xED, 0x7D, 0xFC, 0xF1, 0x5B, 0x4D}};

struct IAudioMediaType : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE IsCompressedFormat(BOOL* pfCompressed) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsEqual(IAudioMediaType* pIAudioType, DWORD* pdwFlags) = 0;
    virtual const WAVEFORMATEX* STDMETHODCALLTYPE GetAudioFormat() = 0;
    virtual HRESULT STDMETHODCALLTYPE GetUncompressedAudioFormat(
        UNCOMPRESSED_AUDIO_FORMAT* pUncompressedAudioFormat) = 0;
};

struct APO_CONNECTION_DESCRIPTOR {
    APO_CONNECTION_BUFFER_TYPE Type;
    UINT_PTR pBuffer;
    UINT32 u32MaxFrameCount;
    IAudioMediaType* pFormat;
    UINT32 u32Signature;
};

struct APO_CONNECTION_PROPERTY {
    UINT_PTR pBuffer;
    UINT32 u32ValidFrameCount;
    APO_BUFFER_FLAGS u32BufferFlags;
    UINT32 u32Signature;
};

struct APOInitBaseStruct {
    UINT32 cbSize;
    CLSID clsid;
};

struct APOInitSystemEffects {
    APOInitBaseStruct APOInit;
    IPropertyStore* pAPOEndpointProperties;
    IPropertyStore* pAPOSystemEffectsProperties;
    void* pReserved;
    IMMDeviceCollection* pDeviceCollection;
};

struct APOInitSystemEffects2 {
    APOInitBaseStruct APOInit;
    IPropertyStore* pAPOEndpointProperties;
    IPropertyStore* pAPOSystemEffectsProperties;
    void* pReserved;
    IMMDeviceCollection* pDeviceCollection;
    UINT32 nSoftwareIoDeviceInCollection;
    UINT32 nSoftwareIoConnectorIndex;
    GUID AudioProcessingMode;
    BOOL InitializeForDiscoveryOnly;
};

// Standard Windows Audio Signal Processing Mode: Default
// {C18E2F7E-933D-4965-B7D1-1EEF228D2AF3}
static const GUID kAUDIO_SIGNALPROCESSINGMODE_DEFAULT = {
    0xC18E2F7E, 0x933D, 0x4965, {0xB7, 0xD1, 0x1E, 0xEF, 0x22, 0x8D, 0x2A, 0xF3}};

// IID_IAudioProcessingObject = {FD7F2B29-24D0-4b5c-B177-592C39F9CA10}
static const GUID kIID_IAudioProcessingObject = {
    0xFD7F2B29, 0x24D0, 0x4B5C, {0xB1, 0x77, 0x59, 0x2C, 0x39, 0xF9, 0xCA, 0x10}};

// IID_IAudioProcessingObjectConfiguration = {0E5ED805-ABA6-49c3-8F9A-2B8C889C4FA8}
static const GUID kIID_IAudioProcessingObjectConfiguration = {
    0x0E5ED805, 0xABA6, 0x49C3, {0x8F, 0x9A, 0x2B, 0x8C, 0x88, 0x9C, 0x4F, 0xA8}};

// IID_IAudioProcessingObjectRT = {9E1D6A6D-DDBC-4e95-A4C7-AD64BA37846C}
static const GUID kIID_IAudioProcessingObjectRT = {
    0x9E1D6A6D, 0xDDBC, 0x4E95, {0xA4, 0xC7, 0xAD, 0x64, 0xBA, 0x37, 0x84, 0x6C}};

struct IAudioProcessingObject : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Reset() = 0;
    virtual HRESULT STDMETHODCALLTYPE GetLatency(HNSTIME* pTime) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRegistrationProperties(void** ppRegProps) = 0;
    virtual HRESULT STDMETHODCALLTYPE Initialize(UINT32 cbDataSize, BYTE* pbyData) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsInputFormatSupported(
        IAudioMediaType* pOppositeFormat,
        IAudioMediaType* pRequestedInputFormat,
        IAudioMediaType** ppSupportedInputFormat) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsOutputFormatSupported(
        IAudioMediaType* pOppositeFormat,
        IAudioMediaType* pRequestedOutputFormat,
        IAudioMediaType** ppSupportedOutputFormat) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetInputChannelCount(UINT32* pu32ChannelCount) = 0;
};

struct IAudioProcessingObjectConfiguration : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE LockForProcess(
        UINT32 u32NumInputConnections,
        APO_CONNECTION_DESCRIPTOR** ppInputConnections,
        UINT32 u32NumOutputConnections,
        APO_CONNECTION_DESCRIPTOR** ppOutputConnections) = 0;
    virtual HRESULT STDMETHODCALLTYPE UnlockForProcess() = 0;
};

struct IAudioProcessingObjectRT : public IUnknown {
    virtual void STDMETHODCALLTYPE APOProcess(
        UINT32 u32NumInputConnections,
        APO_CONNECTION_PROPERTY** ppInputConnections,
        UINT32 u32NumOutputConnections,
        APO_CONNECTION_PROPERTY** ppOutputConnections) = 0;
    virtual UINT32 STDMETHODCALLTYPE CalcInputFrames(UINT32 u32OutputFrameCount) = 0;
    virtual UINT32 STDMETHODCALLTYPE CalcOutputFrames(UINT32 u32InputFrameCount) = 0;
};

class SimpleAudioMediaType final : public IAudioMediaType {
public:
    SimpleAudioMediaType(uint32_t sample_rate, uint16_t channels) : ref_(1) {
        std::memset(&wfx_, 0, sizeof(wfx_));
        wfx_.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        wfx_.Format.nChannels = channels;
        wfx_.Format.nSamplesPerSec = sample_rate;
        wfx_.Format.wBitsPerSample = 32;
        wfx_.Format.nBlockAlign = channels * 4;
        wfx_.Format.nAvgBytesPerSec = sample_rate * wfx_.Format.nBlockAlign;
        wfx_.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        wfx_.Samples.wValidBitsPerSample = 32;
        wfx_.dwChannelMask = (channels == 2) ? (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT) : 0;
        wfx_.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, kIID_IAudioMediaType)) {
            *ppv = static_cast<IAudioMediaType*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE IsCompressedFormat(BOOL* pfCompressed) override {
        if (!pfCompressed) return E_POINTER;
        *pfCompressed = FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE IsEqual(IAudioMediaType* pOther, DWORD* pdwFlags) override {
        if (!pOther || !pdwFlags) return E_POINTER;
        const WAVEFORMATEX* o = pOther->GetAudioFormat();
        *pdwFlags = (o && o->nSamplesPerSec == wfx_.Format.nSamplesPerSec &&
                     o->nChannels == wfx_.Format.nChannels &&
                     o->wBitsPerSample == wfx_.Format.wBitsPerSample)
                        ? 0xFFFFFFFF
                        : 0;
        return S_OK;
    }
    const WAVEFORMATEX* STDMETHODCALLTYPE GetAudioFormat() override {
        return &wfx_.Format;
    }
    HRESULT STDMETHODCALLTYPE GetUncompressedAudioFormat(
        UNCOMPRESSED_AUDIO_FORMAT* pFmt) override {
        if (!pFmt) return E_POINTER;
        pFmt->guidFormatType = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
        pFmt->dwSamplesPerFrame = wfx_.Format.nChannels;
        pFmt->dwBytesPerSampleContainer = 4;
        pFmt->dwValidBitsPerSample = 32;
        pFmt->fFramesPerSecond = static_cast<FLOAT>(wfx_.Format.nSamplesPerSec);
        pFmt->dwChannelMask = wfx_.dwChannelMask;
        return S_OK;
    }

private:
    std::atomic<ULONG> ref_;
    WAVEFORMATEXTENSIBLE wfx_;
};

// Runs a stereo float32 buffer directly through a registered Windows COM APO
// (e.g. Sound Research SEAPOEFX/SEAPOMFX or Realtek APO) initialized with the
// default render endpoint's live property stores.
// Always invoke this inside an isolated child process so proprietary APO quirks
// can never crash the parent profiler.
inline bool process_buffer_via_com_apo(const std::wstring& clsid_str,
                                       uint32_t sample_rate,
                                       const std::vector<float>& input_stereo,
                                       std::vector<float>& output_stereo,
                                       std::string& diag_msg) {
    CLSID clsid{};
    if (FAILED(CLSIDFromString(clsid_str.c_str(), &clsid))) {
        diag_msg = "Invalid CLSID string";
        return false;
    }

    IMMDeviceEnumerator* enumerator = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator),
                                  reinterpret_cast<void**>(&enumerator));
    if (FAILED(hr) || !enumerator) {
        diag_msg = "CoCreateInstance(MMDeviceEnumerator) failed";
        return false;
    }

    IMMDevice* dev = nullptr;
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
    IMMDeviceCollection* coll = nullptr;
    enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &coll);
    enumerator->Release();
    if (FAILED(hr) || !dev) {
        if (coll) coll->Release();
        diag_msg = "GetDefaultAudioEndpoint failed";
        return false;
    }

    IPropertyStore* ep_props = nullptr;
    dev->OpenPropertyStore(STGM_READ, &ep_props);

    IPropertyStore* fx_props = nullptr;
    LPWSTR dev_wid = nullptr;
    if (SUCCEEDED(dev->GetId(&dev_wid)) && dev_wid) {
        fx_props = create_fx_property_store_from_registry(dev_wid);
        CoTaskMemFree(dev_wid);
    }
    if (!fx_props && ep_props) {
        fx_props = ep_props;
        fx_props->AddRef();
    }

    IAudioProcessingObject* apo = nullptr;
    hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, kIID_IAudioProcessingObject,
                          reinterpret_cast<void**>(&apo));
    if (FAILED(hr) || !apo) {
        if (fx_props) fx_props->Release();
        if (ep_props) ep_props->Release();
        if (coll) coll->Release();
        dev->Release();
        char buf[64];
        snprintf(buf, sizeof(buf), "CoCreateInstance(APO) failed hr=0x%08lx",
                 static_cast<unsigned long>(hr));
        diag_msg = buf;
        return false;
    }

    // Try APOInitSystemEffects2 first, then fall back to APOInitSystemEffects
    APOInitSystemEffects2 init2{};
    init2.APOInit.cbSize = sizeof(APOInitSystemEffects2);
    init2.APOInit.clsid = clsid;
    init2.pAPOEndpointProperties = ep_props;
    init2.pAPOSystemEffectsProperties = fx_props;
    init2.pReserved = nullptr;
    init2.pDeviceCollection = coll;
    init2.nSoftwareIoDeviceInCollection = 0;
    init2.nSoftwareIoConnectorIndex = 0;
    init2.AudioProcessingMode = kAUDIO_SIGNALPROCESSINGMODE_DEFAULT;
    init2.InitializeForDiscoveryOnly = FALSE;

    hr = apo->Initialize(sizeof(init2), reinterpret_cast<BYTE*>(&init2));
    if (FAILED(hr)) {
        APOInitSystemEffects init1{};
        init1.APOInit.cbSize = sizeof(APOInitSystemEffects);
        init1.APOInit.clsid = clsid;
        init1.pAPOEndpointProperties = ep_props;
        init1.pAPOSystemEffectsProperties = fx_props;
        init1.pReserved = nullptr;
        init1.pDeviceCollection = coll;
        hr = apo->Initialize(sizeof(init1), reinterpret_cast<BYTE*>(&init1));
    }
    if (FAILED(hr)) {
        char buf[64];
        snprintf(buf, sizeof(buf), "APO::Initialize failed hr=0x%08lx",
                 static_cast<unsigned long>(hr));
        diag_msg = buf;
        apo->Release();
        if (fx_props) fx_props->Release();
        if (ep_props) ep_props->Release();
        if (coll) coll->Release();
        dev->Release();
        return false;
    }

    IAudioProcessingObjectConfiguration* cfg = nullptr;
    IAudioProcessingObjectRT* rt = nullptr;
    apo->QueryInterface(kIID_IAudioProcessingObjectConfiguration, reinterpret_cast<void**>(&cfg));
    apo->QueryInterface(kIID_IAudioProcessingObjectRT, reinterpret_cast<void**>(&rt));
    if (!cfg || !rt) {
        diag_msg = "QueryInterface(APOConfiguration/APORT) failed";
        if (cfg) cfg->Release();
        if (rt) rt->Release();
        apo->Release();
        if (fx_props) fx_props->Release();
        if (ep_props) ep_props->Release();
        if (coll) coll->Release();
        dev->Release();
        return false;
    }

    auto* fmt = new SimpleAudioMediaType(sample_rate, 2);
    const UINT32 block_frames = 480;  // 10 ms at 48 kHz
    std::vector<float> in_blk(block_frames * 2, 0.0f);
    std::vector<float> out_blk(block_frames * 2, 0.0f);

    constexpr UINT32 kDescSig = 0x41504F43;  // 'APOC'
    constexpr UINT32 kPropSig = 0x41504F50;  // 'APOP'

    APO_CONNECTION_DESCRIPTOR in_desc{};
    in_desc.Type = APO_CONNECTION_BUFFER_TYPE_EXTERNAL;
    in_desc.pBuffer = reinterpret_cast<UINT_PTR>(in_blk.data());
    in_desc.u32MaxFrameCount = block_frames;
    in_desc.pFormat = fmt;
    in_desc.u32Signature = kDescSig;

    APO_CONNECTION_DESCRIPTOR out_desc{};
    out_desc.Type = APO_CONNECTION_BUFFER_TYPE_EXTERNAL;
    out_desc.pBuffer = reinterpret_cast<UINT_PTR>(out_blk.data());
    out_desc.u32MaxFrameCount = block_frames;
    out_desc.pFormat = fmt;
    out_desc.u32Signature = kDescSig;

    APO_CONNECTION_DESCRIPTOR* p_in_desc = &in_desc;
    APO_CONNECTION_DESCRIPTOR* p_out_desc = &out_desc;

    hr = cfg->LockForProcess(1, &p_in_desc, 1, &p_out_desc);
    if (FAILED(hr)) {
        char buf[64];
        snprintf(buf, sizeof(buf), "LockForProcess failed hr=0x%08lx",
                 static_cast<unsigned long>(hr));
        diag_msg = buf;
        fmt->Release();
        cfg->Release();
        rt->Release();
        apo->Release();
        if (fx_props) fx_props->Release();
        if (ep_props) ep_props->Release();
        if (coll) coll->Release();
        dev->Release();
        return false;
    }

    const size_t total_frames = input_stereo.size() / 2;
    output_stereo.assign(total_frames * 2, 0.0f);

    APO_CONNECTION_PROPERTY in_prop{};
    in_prop.pBuffer = reinterpret_cast<UINT_PTR>(in_blk.data());
    in_prop.u32BufferFlags = BUFFER_VALID;
    in_prop.u32Signature = kPropSig;

    APO_CONNECTION_PROPERTY out_prop{};
    out_prop.pBuffer = reinterpret_cast<UINT_PTR>(out_blk.data());
    out_prop.u32BufferFlags = BUFFER_VALID;
    out_prop.u32Signature = kPropSig;

    APO_CONNECTION_PROPERTY* p_in_prop = &in_prop;
    APO_CONNECTION_PROPERTY* p_out_prop = &out_prop;

    for (size_t pos = 0; pos < total_frames; pos += block_frames) {
        UINT32 n = static_cast<UINT32>(
            std::min<size_t>(block_frames, total_frames - pos));
        std::memcpy(in_blk.data(), &input_stereo[pos * 2], n * 2 * sizeof(float));
        if (n < block_frames) {
            std::memset(&in_blk[n * 2], 0, (block_frames - n) * 2 * sizeof(float));
        }
        in_prop.u32ValidFrameCount = n;
        in_prop.u32BufferFlags = BUFFER_VALID;
        out_prop.u32ValidFrameCount = n;
        out_prop.u32BufferFlags = BUFFER_VALID;

        rt->APOProcess(1, &p_in_prop, 1, &p_out_prop);
        std::memcpy(&output_stereo[pos * 2], out_blk.data(), n * 2 * sizeof(float));
    }

    cfg->UnlockForProcess();
    fmt->Release();
    cfg->Release();
    rt->Release();
    apo->Release();
    if (fx_props) fx_props->Release();
    if (ep_props) ep_props->Release();
    if (coll) coll->Release();
    dev->Release();

    diag_msg = "OK";
    return true;
}

}  // namespace bo
