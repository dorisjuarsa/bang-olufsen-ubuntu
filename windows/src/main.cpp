#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <initguid.h>
#include <windows.h>
#include <objbase.h>

#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "apo_probe.h"
#include "signals.h"
#include "wasapi_capture.h"
#include "wav_io.h"

namespace {

std::string get_exe_dir() {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring wp(path);
    size_t slash = wp.find_last_of(L"\\/");
    if (slash != std::wstring::npos) wp = wp.substr(0, slash);
    return bo::wide_to_utf8(wp.c_str());
}

std::string get_exe_path() {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return bo::wide_to_utf8(path);
}

std::string timestamp_str() {
    std::time_t now = std::time(nullptr);
    std::tm tm_now{};
    localtime_s(&tm_now, &now);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%d-%H%M%S", &tm_now);
    return buf;
}

std::string sanitize_label(const std::string& s) {
    std::string out;
    for (char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_') {
            out += static_cast<char>(tolower(static_cast<unsigned char>(c)));
        } else if (c == ' ') {
            out += '_';
        }
    }
    return out.empty() ? "default" : out;
}

void ensure_dir(const std::string& path) {
    CreateDirectoryW(bo::utf8_to_wide(path).c_str(), nullptr);
}

// Measures normalized L/R channel energy and cross-channel leakage on the
// Left-only sweep segment to detect whether DSP/stereo processing occurred.
struct SignalMetrics {
    double rms_db = -120.0;
    double peak_db = -120.0;
    double rms_diff_db = 0.0;
    double crosstalk_db = -120.0;  // Right/Left ratio during Left-only sweep
};

SignalMetrics analyze_probe_output(const std::vector<float>& ref_stereo,
                                   const std::vector<float>& out_stereo,
                                   const bo::SweepSpec& spec) {
    SignalMetrics m;
    if (out_stereo.empty()) return m;

    double sum = 0.0;
    double peak = 0.0;
    for (float s : out_stereo) {
        double a = std::abs(static_cast<double>(s));
        sum += a * a;
        if (a > peak) peak = a;
    }
    double rms = std::sqrt(sum / static_cast<double>(out_stereo.size()));
    m.rms_db = (rms > 1e-12) ? 20.0 * std::log10(rms) : -120.0;
    m.peak_db = (peak > 1e-12) ? 20.0 * std::log10(peak) : -120.0;
    m.rms_diff_db = m.rms_db - bo::compute_rms_db(ref_stereo);

    // Check L vs R energy in the middle of the Left-only sweep (with generous margin)
    size_t start = static_cast<size_t>(spec.left_sweep_frame) + spec.sample_rate / 4;
    size_t len = spec.sweep_frames / 2;
    size_t total_frames = out_stereo.size() / 2;
    if (start + len < total_frames) {
        double sum_l = 0.0, sum_r = 0.0;
        for (size_t i = start; i < start + len; ++i) {
            double l = out_stereo[i * 2 + 0];
            double r = out_stereo[i * 2 + 1];
            sum_l += l * l;
            sum_r += r * r;
        }
        double rms_l = std::sqrt(sum_l / static_cast<double>(len));
        double rms_r = std::sqrt(sum_r / static_cast<double>(len));
        if (rms_l > 1e-9 && rms_r > 1e-12) {
            m.crosstalk_db = 20.0 * std::log10(rms_r / rms_l);
        }
    }
    return m;
}

// Launches this executable in isolated child-process mode to probe one COM APO.
bool run_isolated_apo_probe(const std::string& clsid,
                            uint32_t sample_rate,
                            const std::string& out_prefix,
                            std::string& status_out) {
    std::wstring exe = bo::utf8_to_wide(get_exe_path());
    std::wstring cmd = L"\"" + exe + L"\" --apo-worker " + bo::utf8_to_wide(clsid) + L" " +
                       std::to_wstring(sample_rate) + L" \"" + bo::utf8_to_wide(out_prefix) + L"\"";

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmd_mut(cmd.begin(), cmd.end());
    cmd_mut.push_back(L'\0');

    if (!CreateProcessW(nullptr, cmd_mut.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        status_out = "CreateProcess failed";
        return false;
    }

    DWORD wait_rc = WaitForSingleObject(pi.hProcess, 15000);
    DWORD exit_code = 1;
    if (wait_rc == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 124);
        status_out = "Timed out (15s)";
    } else {
        GetExitCodeProcess(pi.hProcess, &exit_code);
        if (exit_code == 0) {
            status_out = "OK";
        } else {
            char buf[64];
            snprintf(buf, sizeof(buf), "Worker exited with code 0x%08lx",
                     static_cast<unsigned long>(exit_code));
            status_out = buf;
        }
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (wait_rc == WAIT_OBJECT_0 && exit_code == 0);
}

int apo_worker_main(const std::string& clsid, uint32_t sr, const std::string& out_prefix) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    bo::SweepSpec sw_spec;
    sw_spec.sample_rate = sr;
    auto sw_ref = bo::generate_true_stereo_probe(sw_spec);

    bo::DynamicsSpec dyn_spec;
    dyn_spec.sample_rate = sr;
    auto dyn_ref = bo::generate_dynamics_probe(dyn_spec);

    std::vector<float> sw_out, dyn_out;
    std::string diag;
    bool ok1 = bo::process_buffer_via_com_apo(bo::utf8_to_wide(clsid), sr, sw_ref, sw_out, diag);
    if (!ok1) {
        std::ofstream log(out_prefix + "_diag.txt");
        log << diag << "\n";
        CoUninitialize();
        return 2;
    }

    bo::write_wav_f32(out_prefix + "_sweep.wav", sw_out, sr, 2);

    std::string diag2;
    if (bo::process_buffer_via_com_apo(bo::utf8_to_wide(clsid), sr, dyn_ref, dyn_out, diag2)) {
        bo::write_wav_f32(out_prefix + "_dynamics.wav", dyn_out, sr, 2);
    }

    auto metrics = analyze_probe_output(sw_ref, sw_out, sw_spec);
    std::ofstream log(out_prefix + "_diag.txt");
    log << "OK rms_db=" << metrics.rms_db
        << " rms_diff_db=" << metrics.rms_diff_db
        << " crosstalk_db=" << metrics.crosstalk_db << "\n";

    CoUninitialize();
    return 0;
}

void write_report_json(const std::string& path,
                       const std::string& label,
                       const std::string& manufacturer,
                       const std::string& model,
                       const bo::EndpointInfo& ep,
                       const bo::SweepSpec& sw_spec,
                       const bo::DynamicsSpec& dyn_spec,
                       const bo::LoopbackResult& lb_sw,
                       const SignalMetrics& lb_metrics,
                       const bo::LoopbackResult& lb_dyn,
                       const std::vector<std::pair<std::string, std::string>>& apo_results) {
    std::ofstream f(path);
    f << std::fixed << std::setprecision(4);
    f << "{\n";
    f << "  \"tool\": \"BO-Profiler\",\n";
    f << "  \"version\": \"1.0.0\",\n";
    f << "  \"preset_label\": \"" << bo::json_escape(label) << "\",\n";
    f << "  \"system\": {\n";
    f << "    \"manufacturer\": \"" << bo::json_escape(manufacturer) << "\",\n";
    f << "    \"model\": \"" << bo::json_escape(model) << "\"\n";
    f << "  },\n";
    f << "  \"endpoint\": {\n";
    f << "    \"id\": \"" << bo::json_escape(ep.id) << "\",\n";
    f << "    \"friendly_name\": \"" << bo::json_escape(ep.friendly_name) << "\",\n";
    f << "    \"device_desc\": \"" << bo::json_escape(ep.device_desc) << "\",\n";
    f << "    \"mix_sample_rate\": " << ep.mix_sample_rate << ",\n";
    f << "    \"mix_channels\": " << ep.mix_channels << ",\n";
    f << "    \"master_volume_scalar\": " << ep.master_volume_scalar << ",\n";
    f << "    \"master_volume_db\": " << ep.master_volume_db << ",\n";
    f << "    \"muted\": " << (ep.muted ? "true" : "false") << ",\n";
    f << "    \"disable_enhancements\": " << (ep.disable_enhancements ? "true" : "false") << "\n";
    f << "  },\n";
    f << "  \"sweep_spec\": {\n";
    f << "    \"sample_rate\": " << sw_spec.sample_rate << ",\n";
    f << "    \"f_start\": " << sw_spec.f_start << ",\n";
    f << "    \"f_end\": " << sw_spec.f_end << ",\n";
    f << "    \"sweep_sec\": " << sw_spec.sweep_sec << ",\n";
    f << "    \"amplitude\": " << sw_spec.amplitude << ",\n";
    f << "    \"left_impulse_frame\": " << sw_spec.left_impulse_frame << ",\n";
    f << "    \"right_impulse_frame\": " << sw_spec.right_impulse_frame << ",\n";
    f << "    \"left_sweep_frame\": " << sw_spec.left_sweep_frame << ",\n";
    f << "    \"right_sweep_frame\": " << sw_spec.right_sweep_frame << ",\n";
    f << "    \"sweep_frames\": " << sw_spec.sweep_frames << "\n";
    f << "  },\n";
    f << "  \"dynamics_spec\": {\n";
    f << "    \"sample_rate\": " << dyn_spec.sample_rate << ",\n";
    f << "    \"step_sec\": " << dyn_spec.step_sec << ",\n";
    f << "    \"gap_sec\": " << dyn_spec.gap_sec << ",\n";
    f << "    \"levels_db\": [-36, -24, -18, -12, -6, -2],\n";
    f << "    \"freqs_hz\": [80, 250, 1000, 3000, 8000]\n";
    f << "  },\n";
    f << "  \"wasapi_loopback\": {\n";
    f << "    \"sweep_ok\": " << (lb_sw.ok ? "true" : "false") << ",\n";
    f << "    \"sweep_error\": \"" << bo::json_escape(lb_sw.error) << "\",\n";
    f << "    \"input_rms_db\": " << lb_sw.input_rms_db << ",\n";
    f << "    \"output_rms_db\": " << lb_metrics.rms_db << ",\n";
    f << "    \"rms_diff_db\": " << lb_metrics.rms_diff_db << ",\n";
    f << "    \"left_to_right_crosstalk_db\": " << lb_metrics.crosstalk_db << ",\n";
    f << "    \"dynamics_ok\": " << (lb_dyn.ok ? "true" : "false") << ",\n";
    f << "    \"mic_backup_ok\": " << (lb_sw.mic_ok ? "true" : "false") << ",\n";
    f << "    \"mic_sample_rate\": " << lb_sw.mic_sample_rate << "\n";
    f << "  },\n";
    f << "  \"registered_apos\": [\n";
    for (size_t i = 0; i < ep.apos.size(); ++i) {
        f << "    {\"role\": \"" << bo::json_escape(ep.apos[i].role)
          << "\", \"clsid\": \"" << bo::json_escape(ep.apos[i].clsid) << "\"}"
          << (i + 1 < ep.apos.size() ? "," : "") << "\n";
    }
    f << "  ],\n";
    f << "  \"direct_apo_probes\": [\n";
    for (size_t i = 0; i < apo_results.size(); ++i) {
        f << "    {\"target\": \"" << bo::json_escape(apo_results[i].first)
          << "\", \"status\": \"" << bo::json_escape(apo_results[i].second) << "\"}"
          << (i + 1 < apo_results.size() ? "," : "") << "\n";
    }
    f << "  ],\n";
    f << "  \"fx_properties_raw\": [\n";
    for (size_t i = 0; i < ep.fx_raw_values.size(); ++i) {
        f << "    {\"key\": \"" << bo::json_escape(ep.fx_raw_values[i].first)
          << "\", \"value\": \"" << bo::json_escape(ep.fx_raw_values[i].second) << "\"}"
          << (i + 1 < ep.fx_raw_values.size() ? "," : "") << "\n";
    }
    f << "  ]\n";
    f << "}\n";
}

bool capture_one_preset(const std::string& session_dir,
                        const std::string& label,
                        const std::string& manufacturer,
                        const std::string& model) {
    std::string preset_dir = session_dir + "\\" + label;
    ensure_dir(preset_dir);

    IMMDevice* dev = nullptr;
    bo::EndpointInfo ep;
    if (!bo::get_default_render_endpoint(&dev, ep)) {
        std::cerr << "[ERROR] Gagal membaca default audio output Windows.\n";
        return false;
    }

    std::cout << "\n------------------------------------------------------------\n";
    std::cout << " Preset Label   : " << label << "\n";
    std::cout << " Audio Endpoint : " << ep.friendly_name << "\n";
    std::cout << " Mix Format     : " << ep.mix_sample_rate << " Hz, " << ep.mix_channels << " ch\n";
    std::cout << " Master Volume  : " << static_cast<int>(std::round(ep.master_volume_scalar * 100.0f))
              << "% (" << std::fixed << std::setprecision(1) << ep.master_volume_db << " dB)"
              << (ep.muted ? " [MUTED!]" : "") << "\n";
    std::cout << " Audio Enhance  : " << (ep.disable_enhancements ? "DISABLED (!)" : "ENABLED") << "\n";
    std::cout << " Detected APOs  : " << ep.apos.size() << " entries\n";
    for (const auto& a : ep.apos) {
        std::cout << "   - " << a.role << ": " << a.clsid << "\n";
    }
    std::cout << "------------------------------------------------------------\n";

    if (ep.muted) {
        std::cout << "[WARN] Speaker sedang di-MUTE! Unmute dulu agar hasil capture optimal.\n";
    }

    const uint32_t sr = ep.mix_sample_rate ? ep.mix_sample_rate : 48000;

    // 1. Generate reference signals
    bo::SweepSpec sw_spec;
    sw_spec.sample_rate = sr;
    auto sw_ref = bo::generate_true_stereo_probe(sw_spec);
    bo::write_wav_f32(preset_dir + "\\sweep_ref.wav", sw_ref, sr, 2);

    bo::DynamicsSpec dyn_spec;
    dyn_spec.sample_rate = sr;
    auto dyn_ref = bo::generate_dynamics_probe(dyn_spec);
    bo::write_wav_f32(preset_dir + "\\dynamics_ref.wav", dyn_ref, sr, 2);

    // 2. Run WASAPI Live Render + Loopback (+ parallel built-in mic acoustic backup)
    std::cout << "[1/3] Menjalankan True-Stereo Sweep Capture (WASAPI Loopback + Mic Backup, ~6 detik)...\n";
    auto lb_sw = bo::run_wasapi_loopback_capture(dev, sw_ref, sr, true);
    SignalMetrics lb_metrics;
    if (lb_sw.ok) {
        bo::write_wav_f32(preset_dir + "\\sweep_loopback.wav", lb_sw.captured, lb_sw.sample_rate, 2);
        lb_metrics = analyze_probe_output(sw_ref, lb_sw.captured, sw_spec);
        std::cout << "      -> Loopback OK! Output RMS=" << std::fixed << std::setprecision(2)
                  << lb_metrics.rms_db << " dBFS (delta=" << lb_metrics.rms_diff_db
                  << " dB, L->R crosstalk=" << lb_metrics.crosstalk_db << " dB)\n";
    } else {
        std::cout << "      -> Loopback GAGAL: " << lb_sw.error << "\n";
    }
    if (lb_sw.mic_ok) {
        bo::write_wav_f32(preset_dir + "\\sweep_mic.wav", lb_sw.mic_captured,
                          lb_sw.mic_sample_rate, lb_sw.mic_channels);
        std::cout << "      -> Mic Acoustic Backup OK! (" << lb_sw.mic_sample_rate << " Hz, "
                  << lb_sw.mic_channels << " ch)\n";
    }

    std::cout << "[2/3] Menjalankan Multi-Level Dynamics Capture (~4 detik)...\n";
    auto lb_dyn = bo::run_wasapi_loopback_capture(dev, dyn_ref, sr, true);
    if (lb_dyn.ok) {
        bo::write_wav_f32(preset_dir + "\\dynamics_loopback.wav", lb_dyn.captured, lb_dyn.sample_rate, 2);
        std::cout << "      -> Loopback OK! (" << (lb_dyn.captured.size() / 2) << " frames)\n";
    } else {
        std::cout << "      -> Loopback GAGAL: " << lb_dyn.error << "\n";
    }
    if (lb_dyn.mic_ok) {
        bo::write_wav_f32(preset_dir + "\\dynamics_mic.wav", lb_dyn.mic_captured,
                          lb_dyn.mic_sample_rate, lb_dyn.mic_channels);
    }

    dev->Release();

    // 3. Direct Isolated COM APO Probe (generic for every unique APO CLSID found)
    std::cout << "[3/3] Mencoba Direct COM APO Probe (mode silent/exact untuk semua APO terdaftar)...\n";
    std::set<std::string> seen_clsids;
    std::vector<std::pair<std::string, std::string>> apo_results;
    int idx = 0;
    for (const auto& a : ep.apos) {
        if (!seen_clsids.insert(a.clsid).second) continue;
        ++idx;
        std::string tag = "apo_" + std::to_string(idx) + "_" + sanitize_label(a.role);
        std::string prefix = preset_dir + "\\" + tag;
        std::string status;
        bool ok = run_isolated_apo_probe(a.clsid, sr, prefix, status);

        // Read worker diagnostic text if available
        std::ifstream diag_in(prefix + "_diag.txt");
        std::string diag_line;
        if (diag_in && std::getline(diag_in, diag_line) && !diag_line.empty()) {
            status = diag_line;
        }
        std::cout << "      - " << a.role << " " << a.clsid << " => "
                  << (ok ? "SUCCESS (" + status + ")" : "SKIP/FAIL (" + status + ")") << "\n";
        apo_results.push_back({a.role + " " + a.clsid, status});
    }

    write_report_json(preset_dir + "\\report.json", label, manufacturer, model, ep,
                      sw_spec, dyn_spec, lb_sw, lb_metrics, lb_dyn, apo_results);
    std::cout << "[DONE] Tersimpan di: " << preset_dir << "\n";
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);

    // Internal isolated worker mode for safe third-party COM APO probing
    if (argc == 5 && std::string(argv[1]) == "--apo-worker") {
        std::string clsid = argv[2];
        uint32_t sr = static_cast<uint32_t>(std::stoul(argv[3]));
        std::string out_prefix = argv[4];
        return apo_worker_main(clsid, sr, out_prefix);
    }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        std::cerr << "[ERROR] CoInitializeEx failed.\n";
        return 1;
    }

    std::string mfg = bo::read_reg_string(
        HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"SystemManufacturer");
    std::string model = bo::read_reg_string(
        HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"SystemProductName");

    std::cout << "============================================================\n";
    std::cout << "  BO-Profiler v1.0 — Windows Audio DSP Extractor for Linux  \n";
    std::cout << "============================================================\n";
    std::cout << " System : " << mfg << " - " << model << "\n";
    std::cout << " Tip    : Pastikan Speaker Internal aktif (cabut headset),\n";
    std::cout << "          volume sekitar 60-80%, dan efek B&O dalam kondisi ON.\n";

    std::string base_dir = get_exe_dir();
    std::string session_dir = base_dir + "\\BO-Capture-" + timestamp_str();
    ensure_dir(session_dir);

    std::string first_label = (argc >= 2) ? sanitize_label(argv[1]) : "music";
    capture_one_preset(session_dir, first_label, mfg, model);

    // Optional multi-preset loop so user can capture Music, Movie, Voice, Bypass in 1 boot!
    if (argc < 2) {
        while (true) {
            std::cout << "\n============================================================\n";
            std::cout << "Ingin capture preset lain (misal ganti ke Movie / Voice / Off\n";
            std::cout << "di HP Audio Control, lalu ketik nama preset: movie / voice / off)?\n";
            std::cout << "Ketik nama preset + Enter, atau langsung tekan Enter untuk selesai: ";
            std::string next_label;
            if (!std::getline(std::cin, next_label) || next_label.empty()) {
                break;
            }
            capture_one_preset(session_dir, sanitize_label(next_label), mfg, model);
        }
    }

    std::cout << "\n============================================================\n";
    std::cout << " SEMUA CAPTURE SELESAI!\n";
    std::cout << " Folder hasil: " << session_dir << "\n";
    std::cout << " Bawa folder ini ke Ubuntu -> ubuntu/captures/\n";
    std::cout << "============================================================\n";

    CoUninitialize();
    return 0;
}
