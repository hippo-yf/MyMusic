#pragma once
#include <fstream>
#include <filesystem>
#include <stdexcept>

// PCM silence lets the real Windows decoder and audio clock run without sound.
static void makeWave(const std::filesystem::path& path) {
    std::ofstream f(path, std::ios::binary);
    const auto put = [&f](unsigned value, int bytes) {
        for (int i = 0; i < bytes; ++i) f.put(static_cast<char>(value >> (8 * i)));
    };
    constexpr int samples = 8 * 44100;
    f << "RIFF"; put(36 + samples * 2, 4); f << "WAVEfmt ";
    put(16, 4); put(1, 2); put(1, 2); put(44100, 4); put(88200, 4);
    put(2, 2); put(16, 2); f << "data"; put(samples * 2, 4);
    f << std::string(samples * 2, '\0');
    if (!f.good()) throw std::runtime_error("create audio fixture");
}
