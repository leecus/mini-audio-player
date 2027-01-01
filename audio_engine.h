#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct TrackInfo {
    std::wstring filePath;
    std::wstring fileName;
    std::wstring title;
    std::wstring artist;
    std::wstring album;
    std::wstring codecName;
    uint64_t fileSize = 0;
    double durationSec = 0.0;
    uint32_t sampleRate = 0;
    uint32_t channels = 0;
    uint32_t bitrateBps = 0;
    std::vector<uint8_t> coverArtBytes;
};

enum class PlayState {
    Stopped = 0,
    Playing,
    Paused
};

// Utility: check if file extension is a supported audio format
bool IsSupportedAudioFile(const std::wstring& path);

// Extract embedded album art bytes (JPEG/PNG) from MP3 (ID3v2 APIC), FLAC (PICTURE), or M4A/MP4 (covr).
std::vector<uint8_t> ExtractEmbeddedCoverArt(const std::wstring& filePath);

class AudioEngine {
public:
    static constexpr int kSpectrumBars = 32;

    AudioEngine();
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    bool Initialize(HWND notifyHwnd, UINT trackEndedMsg);
    void Shutdown();

    // Load a file and optionally begin playing immediately.
    bool LoadFile(const std::wstring& filePath, bool autoPlay = true);
    void StopAndClose();

    void Play();
    void Pause();
    void TogglePlayPause();
    void Seek(double seconds);
    void SeekRelative(double deltaSeconds);

    void SetVolume(float vol01);   // 0.0 .. 1.0
    float GetVolume() const;
    void SetMuted(bool muted);
    bool IsMuted() const;
    void ToggleMute();

    void SetSpeed(float speed);    // 0.5 .. 2.0
    float GetSpeed() const;

    PlayState GetState() const;
    double GetPositionSec() const;
    double GetDurationSec() const;
    TrackInfo GetTrackInfo() const;
    std::wstring GetLastError() const;

    // Fills 32 normalized [0, 1] spectrum bar heights (with smooth decay).
    void GetSpectrum(float outBars[kSpectrumBars]);

    // Headless decode test helper: decodes up to maxFrames PCM float frames without WASAPI.
    static bool ProbeAudioFile(const std::wstring& filePath, TrackInfo& outInfo, uint32_t& outDecodedFrames);

private:
    struct Impl;
    Impl* impl_ = nullptr;
};
