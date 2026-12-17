#pragma once

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace bo {

// Writes an interleaved IEEE 754 32-bit float WAV file (format tag = 3).
inline bool write_wav_f32(const std::string& path,
                          const std::vector<float>& samples,
                          uint32_t sample_rate,
                          uint16_t channels) {
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;

    const uint16_t format_tag = 3;  // WAVE_FORMAT_IEEE_FLOAT
    const uint16_t bits_per_sample = 32;
    const uint16_t block_align = channels * (bits_per_sample / 8);
    const uint32_t byte_rate = sample_rate * block_align;
    const uint32_t data_bytes = static_cast<uint32_t>(samples.size() * sizeof(float));
    const uint32_t fmt_chunk_size = 16;
    const uint32_t riff_size = 4 + (8 + fmt_chunk_size) + (8 + data_bytes);

    auto write_u16 = [&](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    auto write_u32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };

    out.write("RIFF", 4);
    write_u32(riff_size);
    out.write("WAVE", 4);

    out.write("fmt ", 4);
    write_u32(fmt_chunk_size);
    write_u16(format_tag);
    write_u16(channels);
    write_u32(sample_rate);
    write_u32(byte_rate);
    write_u16(block_align);
    write_u16(bits_per_sample);

    out.write("data", 4);
    write_u32(data_bytes);
    if (!samples.empty()) {
        out.write(reinterpret_cast<const char*>(samples.data()), data_bytes);
    }
    return out.good();
}

}  // namespace bo
