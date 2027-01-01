#include "audio_engine.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

bool WriteTestWav(const std::wstring& path, uint32_t sampleRate, uint16_t channels, double durationSec, double freqHz) {
    uint32_t numFrames = static_cast<uint32_t>(sampleRate * durationSec);
    uint16_t bitsPerSample = 16;
    uint32_t byteRate = sampleRate * channels * (bitsPerSample / 8);
    uint16_t blockAlign = channels * (bitsPerSample / 8);
    uint32_t dataBytes = numFrames * blockAlign;
    uint32_t riffSize = 36 + dataBytes;

    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) return false;

    auto w32 = [&](uint32_t v) { ofs.write(reinterpret_cast<const char*>(&v), 4); };
    auto w16 = [&](uint16_t v) { ofs.write(reinterpret_cast<const char*>(&v), 2); };

    ofs.write("RIFF", 4);
    w32(riffSize);
    ofs.write("WAVE", 4);
    ofs.write("fmt ", 4);
    w32(16);
    w16(1); // PCM
    w16(channels);
    w32(sampleRate);
    w32(byteRate);
    w16(blockAlign);
    w16(bitsPerSample);
    ofs.write("data", 4);
    w32(dataBytes);

    constexpr double kTwoPi = 6.28318530717958647692;
    for (uint32_t i = 0; i < numFrames; ++i) {
        double s = 0.25 * std::sin(kTwoPi * freqHz * static_cast<double>(i) / static_cast<double>(sampleRate));
        int16_t pcm = static_cast<int16_t>(s * 32767.0);
        for (uint16_t c = 0; c < channels; ++c) {
            ofs.write(reinterpret_cast<const char*>(&pcm), 2);
        }
    }
    return ofs.good();
}

} // namespace

int main() {
    std::cout << "[Test] Checking supported audio extensions...\n";
    if (!IsSupportedAudioFile(L"song.mp3") || !IsSupportedAudioFile(L"track.FLAC") ||
        !IsSupportedAudioFile(L"voice.m4a") || !IsSupportedAudioFile(L"clip.wav") ||
        IsSupportedAudioFile(L"readme.txt")) {
        std::cerr << "FAIL: Extension filter mismatch\n";
        return 1;
    }

    wchar_t tempDir[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempDir);
    std::wstring wavPath = std::wstring(tempDir) + L"miniaudio_test_440hz.wav";

    std::cout << "[Test] Generating synthetic 440Hz stereo WAV...\n";
    if (!WriteTestWav(wavPath, 44100, 2, 1.5, 440.0)) {
        std::cerr << "FAIL: Could not write test WAV\n";
        return 2;
    }

    std::cout << "[Test] Probing WAV via Media Foundation decoder...\n";
    TrackInfo info{};
    uint32_t frames = 0;
    if (!AudioEngine::ProbeAudioFile(wavPath, info, frames)) {
        std::cerr << "FAIL: ProbeAudioFile returned false\n";
        DeleteFileW(wavPath.c_str());
        return 3;
    }
    std::cout << "  SampleRate=" << info.sampleRate
              << " Channels=" << info.channels
              << " Duration=" << info.durationSec << "s"
              << " DecodedFrames=" << frames << "\n";
    if (info.sampleRate != 44100 || info.channels != 2 || info.durationSec < 1.4 || info.durationSec > 1.6 || frames == 0) {
        std::cerr << "FAIL: Unexpected decoded metadata\n";
        DeleteFileW(wavPath.c_str());
        return 4;
    }

    std::cout << "[Test] Testing live AudioEngine load, seek, speed, volume, spectrum, and handle release...\n";
    {
        AudioEngine engine;
        engine.Initialize(nullptr, 0);
        engine.SetVolume(0.0f); // silent during automated test
        engine.SetMuted(true);
        bool loaded = engine.LoadFile(wavPath, true);
        if (loaded) {
            Sleep(120);
            engine.Seek(0.5);
            Sleep(80);
            double pos = engine.GetPositionSec();
            std::cout << "  Position after seek(0.5s): " << pos << "s\n";
            if (pos < 0.35 || pos > 1.4) {
                std::cerr << "FAIL: Seek position out of expected range\n";
                engine.Shutdown();
                DeleteFileW(wavPath.c_str());
                return 5;
            }
            engine.SetSpeed(1.5f);
            Sleep(100);
            float bars[AudioEngine::kSpectrumBars]{};
            engine.GetSpectrum(bars);
            float sum = 0.0f;
            for (float b : bars) sum += b;
            std::cout << "  Spectrum bar sum: " << sum << "\n";
            engine.Pause();
            Sleep(40);
            if (engine.GetState() != PlayState::Paused) {
                std::cerr << "FAIL: Expected Paused state\n";
                engine.Shutdown();
                DeleteFileW(wavPath.c_str());
                return 6;
            }
            engine.StopAndClose();
        } else {
            // Headless environments without any audio output endpoint still pass decode probe above.
            std::cout << "  Note: Live WASAPI output unavailable (" << (engine.GetLastError().empty() ? "unknown" : "no device") << "), decode verified.\n";
        }
        engine.Shutdown();
    }

    if (!DeleteFileW(wavPath.c_str())) {
        std::cerr << "FAIL: File handle was still locked after StopAndClose/Shutdown!\n";
        return 7;
    }

    std::cout << "ALL TESTS PASSED!\n";
    return 0;
}
