#pragma once

#include <cmath>
#include <cstdint>
#include <vector>

namespace bo {

constexpr double kPi = 3.14159265358979323846;

struct SweepSpec {
    uint32_t sample_rate = 48000;
    double f_start = 20.0;
    double f_end = 20000.0;
    double sweep_sec = 2.0;
    double pad_sec = 0.35;
    double amplitude = 0.25;  // ~ -12 dBFS (avoids brickwall limiter)
    // Offsets in frames for analyzer alignment
    uint32_t left_impulse_frame = 0;
    uint32_t right_impulse_frame = 0;
    uint32_t left_sweep_frame = 0;
    uint32_t right_sweep_frame = 0;
    uint32_t sweep_frames = 0;
};

// Generates a stereo (2-ch interleaved) probe signal:
//   1) Sync marker (short 1 kHz burst) + silence
//   2) Left-only Dirac impulse
//   3) Right-only Dirac impulse
//   4) Left-only logarithmic sine sweep (20 Hz -> 20 kHz) -> measures H_LL & H_LR
//   5) Right-only logarithmic sine sweep (20 Hz -> 20 kHz) -> measures H_RL & H_RR
inline std::vector<float> generate_true_stereo_probe(SweepSpec& spec) {
    const uint32_t sr = spec.sample_rate;
    const uint32_t pad = static_cast<uint32_t>(spec.pad_sec * sr);
    const uint32_t imp_tail = static_cast<uint32_t>(0.35 * sr);
    const uint32_t sw_frames = static_cast<uint32_t>(spec.sweep_sec * sr);
    spec.sweep_frames = sw_frames;

    const uint32_t total_frames = pad + imp_tail + imp_tail + sw_frames + pad + sw_frames + pad;
    std::vector<float> buf(static_cast<size_t>(total_frames) * 2, 0.0f);

    uint32_t cursor = pad;

    // 1) Left-only Dirac impulse (-6 dBFS)
    spec.left_impulse_frame = cursor;
    buf[cursor * 2 + 0] = 0.5f;
    cursor += imp_tail;

    // 2) Right-only Dirac impulse (-6 dBFS)
    spec.right_impulse_frame = cursor;
    buf[cursor * 2 + 1] = 0.5f;
    cursor += imp_tail;

    // Helper for Farina logarithmic sine sweep with smooth fade-in/out
    const double w1 = 2.0 * kPi * spec.f_start;
    const double T = static_cast<double>(sw_frames) / static_cast<double>(sr);
    const double ratio = spec.f_end / spec.f_start;
    const double K = (T * w1) / std::log(ratio);
    const double L = T / std::log(ratio);
    const uint32_t fade = static_cast<uint32_t>(0.01 * sr);  // 10 ms Hann fade

    auto write_sweep = [&](uint32_t start_frame, int channel) {
        for (uint32_t i = 0; i < sw_frames; ++i) {
            double t = static_cast<double>(i) / static_cast<double>(sr);
            double phase = K * (std::exp(t / L) - 1.0);
            double env = 1.0;
            if (i < fade) {
                env = 0.5 * (1.0 - std::cos(kPi * i / fade));
            } else if (i > sw_frames - fade) {
                env = 0.5 * (1.0 - std::cos(kPi * (sw_frames - i) / fade));
            }
            float sample = static_cast<float>(spec.amplitude * env * std::sin(phase));
            buf[(start_frame + i) * 2 + channel] = sample;
        }
    };

    // 3) Left-only sweep
    spec.left_sweep_frame = cursor;
    write_sweep(cursor, 0);
    cursor += sw_frames + pad;

    // 4) Right-only sweep
    spec.right_sweep_frame = cursor;
    write_sweep(cursor, 1);

    return buf;
}

struct DynamicsSpec {
    uint32_t sample_rate = 48000;
    double step_sec = 0.45;
    double gap_sec = 0.15;
    std::vector<double> levels_db = {-36.0, -24.0, -18.0, -12.0, -6.0, -2.0};
    std::vector<double> freqs_hz = {80.0, 250.0, 1000.0, 3000.0, 8000.0};
};

// Generates a stereo stepped multi-tone dynamics probe to measure multiband
// compressor / dynamic bass / limiter transfer functions across input levels.
inline std::vector<float> generate_dynamics_probe(const DynamicsSpec& spec) {
    const uint32_t sr = spec.sample_rate;
    const uint32_t lead_pad = static_cast<uint32_t>(0.25 * sr);
    const uint32_t step_frames = static_cast<uint32_t>(spec.step_sec * sr);
    const uint32_t gap_frames = static_cast<uint32_t>(spec.gap_sec * sr);
    const uint32_t fade = static_cast<uint32_t>(0.01 * sr);

    const uint32_t total_frames =
        lead_pad + static_cast<uint32_t>(spec.levels_db.size()) * (step_frames + gap_frames) + lead_pad;
    std::vector<float> buf(static_cast<size_t>(total_frames) * 2, 0.0f);

    // Deterministic crest-minimized phases for 5-band multitone
    const double phases[5] = {0.0, 1.1, 2.5, 0.7, 3.9};
    const double norm = 1.0 / static_cast<double>(spec.freqs_hz.size());

    uint32_t cursor = lead_pad;
    for (double db : spec.levels_db) {
        double gain = std::pow(10.0, db / 20.0);
        for (uint32_t i = 0; i < step_frames; ++i) {
            double t = static_cast<double>(i) / static_cast<double>(sr);
            double sum = 0.0;
            for (size_t k = 0; k < spec.freqs_hz.size(); ++k) {
                sum += std::sin(2.0 * kPi * spec.freqs_hz[k] * t + phases[k % 5]);
            }
            double env = 1.0;
            if (i < fade) {
                env = 0.5 * (1.0 - std::cos(kPi * i / fade));
            } else if (i > step_frames - fade) {
                env = 0.5 * (1.0 - std::cos(kPi * (step_frames - i) / fade));
            }
            float val = static_cast<float>(gain * norm * env * sum);
            buf[(cursor + i) * 2 + 0] = val;
            buf[(cursor + i) * 2 + 1] = val;
        }
        cursor += step_frames + gap_frames;
    }
    return buf;
}

}  // namespace bo
