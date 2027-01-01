#include "audio_engine.h"

#include <audioclient.h>
#include <comdef.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <propkey.h>
#include <propsys.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>

using Microsoft::WRL::ComPtr;

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr int kFftSize = 512;

std::wstring ToLowerW(std::wstring s) {
    for (auto& ch : s) {
        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
    }
    return s;
}

std::wstring GetExtensionLower(const std::wstring& path) {
    const wchar_t* ext = PathFindExtensionW(path.c_str());
    if (!ext || !*ext) return L"";
    return ToLowerW(ext);
}

std::wstring GetFileNameOnly(const std::wstring& path) {
    const wchar_t* name = PathFindFileNameW(path.c_str());
    return name ? std::wstring(name) : path;
}

std::wstring StripExtension(const std::wstring& fileName) {
    size_t dot = fileName.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0) return fileName;
    return fileName.substr(0, dot);
}

std::wstring SubtypeToCodecName(const GUID& subtype, const std::wstring& ext) {
    if (subtype == MFAudioFormat_MP3) return L"MP3";
    if (subtype == MFAudioFormat_FLAC) return L"FLAC";
    if (subtype == MFAudioFormat_AAC || subtype == MFAudioFormat_ADTS) return L"AAC";
    if (subtype == MFAudioFormat_ALAC) return L"ALAC";
    if (subtype == MFAudioFormat_PCM || subtype == MFAudioFormat_Float) return L"PCM";
    if (subtype == MFAudioFormat_WMAudioV8 || subtype == MFAudioFormat_WMAudioV9 || subtype == MFAudioFormat_WMAudio_Lossless) return L"WMA";
    if (subtype == MFAudioFormat_Opus) return L"OPUS";
    if (subtype == MFAudioFormat_AMR_NB || subtype == MFAudioFormat_AMR_WB) return L"AMR";
    if (!ext.empty() && ext[0] == L'.') {
        std::wstring up = ext.substr(1);
        for (auto& ch : up) {
            if (ch >= L'a' && ch <= L'z') ch = static_cast<wchar_t>(ch - L'a' + L'A');
        }
        return up;
    }
    return L"AUDIO";
}

void ReadShellMetadata(const std::wstring& path, TrackInfo& info) {
    ComPtr<IPropertyStore> store;
    HRESULT hr = SHGetPropertyStoreFromParsingName(
        path.c_str(), nullptr, GPS_DEFAULT | GPS_BESTEFFORT, IID_PPV_ARGS(&store));
    if (FAILED(hr) || !store) return;

    auto readStr = [&](const PROPERTYKEY& key) -> std::wstring {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        std::wstring result;
        if (SUCCEEDED(store->GetValue(key, &pv))) {
            if (pv.vt == VT_LPWSTR && pv.pwszVal) {
                result = pv.pwszVal;
            } else if (pv.vt == (VT_VECTOR | VT_LPWSTR) && pv.calpwstr.cElems > 0) {
                for (ULONG i = 0; i < pv.calpwstr.cElems; ++i) {
                    if (!pv.calpwstr.pElems[i]) continue;
                    if (!result.empty()) result += L" / ";
                    result += pv.calpwstr.pElems[i];
                }
            }
        }
        PropVariantClear(&pv);
        return result;
    };

    std::wstring title = readStr(PKEY_Title);
    std::wstring artist = readStr(PKEY_Music_Artist);
    if (artist.empty()) artist = readStr(PKEY_Music_AlbumArtist);
    std::wstring album = readStr(PKEY_Music_AlbumTitle);

    if (!title.empty()) info.title = title;
    if (!artist.empty()) info.artist = artist;
    if (!album.empty()) info.album = album;
}

uint32_t ReadBE32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint32_t ReadSynchsafe32(const uint8_t* p) {
    return ((static_cast<uint32_t>(p[0]) & 0x7F) << 21) |
           ((static_cast<uint32_t>(p[1]) & 0x7F) << 14) |
           ((static_cast<uint32_t>(p[2]) & 0x7F) << 7) |
           (static_cast<uint32_t>(p[3]) & 0x7F);
}

bool LooksLikeImage(const uint8_t* data, size_t size) {
    if (size < 12) return false;
    // JPEG
    if (data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) return true;
    // PNG
    if (data[0] == 0x89 && data[1] == 0x50 && data[2] == 0x4E && data[3] == 0x47) return true;
    // GIF
    if (data[0] == 'G' && data[1] == 'I' && data[2] == 'F') return true;
    // BMP
    if (data[0] == 'B' && data[1] == 'M') return true;
    // WEBP
    if (std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WEBP", 4) == 0) return true;
    return false;
}

std::vector<uint8_t> ExtractId3Cover(const std::vector<uint8_t>& buf) {
    if (buf.size() < 10 || std::memcmp(buf.data(), "ID3", 3) != 0) return {};
    uint8_t ver = buf[3];
    if (ver != 3 && ver != 4) return {};
    uint8_t flags = buf[5];
    size_t tagSize = ReadSynchsafe32(buf.data() + 6);
    size_t limit = std::min(buf.size(), 10 + tagSize);
    size_t pos = 10;

    if (flags & 0x40) {
        if (pos + 4 > limit) return {};
        size_t extSize = (ver == 4) ? ReadSynchsafe32(buf.data() + pos) : ReadBE32(buf.data() + pos);
        pos += (ver == 4) ? extSize : (4 + extSize);
    }

    while (pos + 10 <= limit) {
        if (buf[pos] == 0) break;
        bool isApic = (std::memcmp(buf.data() + pos, "APIC", 4) == 0);
        size_t frameSize = (ver == 4) ? ReadSynchsafe32(buf.data() + pos + 4) : ReadBE32(buf.data() + pos + 4);
        pos += 10;
        if (frameSize == 0 || pos + frameSize > limit) break;

        if (isApic && frameSize > 16) {
            const uint8_t* f = buf.data() + pos;
            size_t i = 0;
            uint8_t encoding = f[i++];
            // MIME type (null-terminated)
            while (i < frameSize && f[i] != 0) ++i;
            if (i < frameSize) ++i;
            // Picture type
            if (i < frameSize) ++i;
            // Description (null-terminated according to encoding)
            if (encoding == 1 || encoding == 2) {
                while (i + 1 < frameSize && !(f[i] == 0 && f[i + 1] == 0)) i += 2;
                if (i + 1 < frameSize) i += 2;
            } else {
                while (i < frameSize && f[i] != 0) ++i;
                if (i < frameSize) ++i;
            }
            if (i < frameSize && LooksLikeImage(f + i, frameSize - i)) {
                return std::vector<uint8_t>(f + i, f + frameSize);
            }
        }
        pos += frameSize;
    }
    return {};
}

std::vector<uint8_t> ExtractFlacCover(const std::vector<uint8_t>& buf) {
    if (buf.size() < 8 || std::memcmp(buf.data(), "fLaC", 4) != 0) return {};
    size_t pos = 4;
    while (pos + 4 <= buf.size()) {
        uint8_t header = buf[pos];
        bool isLast = (header & 0x80) != 0;
        uint8_t blockType = header & 0x7F;
        size_t blockLen = (static_cast<size_t>(buf[pos + 1]) << 16) |
                          (static_cast<size_t>(buf[pos + 2]) << 8) |
                          static_cast<size_t>(buf[pos + 3]);
        pos += 4;
        if (pos + blockLen > buf.size()) break;
        if (blockType == 6 && blockLen > 32) {
            const uint8_t* p = buf.data() + pos;
            size_t i = 4; // skip picture type
            if (i + 4 > blockLen) break;
            uint32_t mimeLen = ReadBE32(p + i);
            i += 4 + mimeLen;
            if (i + 4 > blockLen) break;
            uint32_t descLen = ReadBE32(p + i);
            i += 4 + descLen + 16; // width, height, depth, colors
            if (i + 4 > blockLen) break;
            uint32_t picLen = ReadBE32(p + i);
            i += 4;
            if (i + picLen <= blockLen && LooksLikeImage(p + i, picLen)) {
                return std::vector<uint8_t>(p + i, p + i + picLen);
            }
        }
        pos += blockLen;
        if (isLast) break;
    }
    return {};
}

std::vector<uint8_t> FindMp4Covr(const uint8_t* data, size_t size, int depth = 0) {
    if (depth > 8) return {};
    size_t pos = 0;
    while (pos + 8 <= size) {
        uint64_t boxSize = ReadBE32(data + pos);
        const char* type = reinterpret_cast<const char*>(data + pos + 4);
        size_t hdr = 8;
        if (boxSize == 1 && pos + 16 <= size) {
            boxSize = (static_cast<uint64_t>(ReadBE32(data + pos + 8)) << 32) | ReadBE32(data + pos + 12);
            hdr = 16;
        } else if (boxSize == 0) {
            boxSize = size - pos;
        }
        if (boxSize < hdr || pos + boxSize > size) break;

        if (std::memcmp(type, "covr", 4) == 0) {
            size_t sub = pos + hdr;
            size_t end = pos + static_cast<size_t>(boxSize);
            while (sub + 16 <= end) {
                uint32_t ds = ReadBE32(data + sub);
                if (ds < 16 || sub + ds > end) break;
                if (std::memcmp(data + sub + 4, "data", 4) == 0) {
                    const uint8_t* img = data + sub + 16;
                    size_t imgLen = ds - 16;
                    if (LooksLikeImage(img, imgLen)) {
                        return std::vector<uint8_t>(img, img + imgLen);
                    }
                }
                sub += ds;
            }
        } else if (std::memcmp(type, "moov", 4) == 0 ||
                   std::memcmp(type, "udta", 4) == 0 ||
                   std::memcmp(type, "ilst", 4) == 0) {
            auto r = FindMp4Covr(data + pos + hdr, static_cast<size_t>(boxSize) - hdr, depth + 1);
            if (!r.empty()) return r;
        } else if (std::memcmp(type, "meta", 4) == 0 && boxSize > hdr + 4) {
            // MP4 meta box has 4-byte version/flags before children
            auto r = FindMp4Covr(data + pos + hdr + 4, static_cast<size_t>(boxSize) - hdr - 4, depth + 1);
            if (!r.empty()) return r;
        }
        pos += static_cast<size_t>(boxSize);
    }
    return {};
}

// Lightweight stereo WSOLA time-stretcher (pitch-preserving speed change).
class WsolaStretcher {
public:
    void Configure(uint32_t sampleRate, uint32_t channels) {
        sampleRate_ = std::max(8000u, sampleRate);
        channels_ = std::clamp(channels, 1u, 2u);
        winFrames_ = std::clamp(sampleRate_ / 40u, 256u, 2048u); // ~25ms window
        if (winFrames_ % 2 != 0) winFrames_++;
        overlapFrames_ = winFrames_ / 2;
        searchFrames_ = winFrames_ / 3;
        hann_.resize(overlapFrames_);
        for (uint32_t i = 0; i < overlapFrames_; ++i) {
            hann_[i] = 0.5f * (1.0f - std::cos(kPi * static_cast<float>(i) / static_cast<float>(overlapFrames_)));
        }
        Reset();
    }

    void Reset() {
        inBuf_.clear();
        prevTail_.assign(overlapFrames_ * channels_, 0.0f);
        hasPrev_ = false;
        fracInPos_ = 0.0;
    }

    void PushInput(const float* data, size_t frames) {
        if (frames == 0) return;
        inBuf_.insert(inBuf_.end(), data, data + frames * channels_);
    }

    size_t AvailableInputFrames() const {
        return channels_ ? (inBuf_.size() / channels_) : 0;
    }

    // Produces time-stretched frames into outBuf. Returns number of input frames consumed.
    size_t Process(float speed, std::vector<float>& outBuf) {
        speed = std::clamp(speed, 0.5f, 2.0f);
        if (std::fabs(speed - 1.0f) < 0.01f) {
            size_t avail = AvailableInputFrames();
            if (avail > 0) {
                outBuf.insert(outBuf.end(), inBuf_.begin(), inBuf_.end());
                inBuf_.clear();
                hasPrev_ = false;
                fracInPos_ = 0.0;
            }
            return avail;
        }

        size_t consumedTotal = 0;
        const size_t minNeeded = winFrames_ + searchFrames_ + overlapFrames_ + 16;

        while (AvailableInputFrames() >= minNeeded) {
            size_t basePos = static_cast<size_t>(fracInPos_);
            if (basePos + winFrames_ + searchFrames_ > AvailableInputFrames()) break;

            size_t bestOffset = 0;
            if (hasPrev_) {
                double bestCorr = -1e30;
                const size_t stride = 4; // speed optimization
                for (size_t s = 0; s <= searchFrames_; s += 2) {
                    double corr = 0.0;
                    const float* cand = inBuf_.data() + (basePos + s) * channels_;
                    for (size_t i = 0; i < overlapFrames_; i += stride) {
                        corr += static_cast<double>(prevTail_[i * channels_]) *
                                static_cast<double>(cand[i * channels_]);
                    }
                    if (corr > bestCorr) {
                        bestCorr = corr;
                        bestOffset = s;
                    }
                }
            }

            size_t pick = basePos + bestOffset;
            size_t outStart = outBuf.size();
            outBuf.resize(outStart + overlapFrames_ * channels_);

            const float* src = inBuf_.data() + pick * channels_;
            if (!hasPrev_) {
                std::memcpy(outBuf.data() + outStart, src, overlapFrames_ * channels_ * sizeof(float));
            } else {
                for (uint32_t i = 0; i < overlapFrames_; ++i) {
                    float wIn = hann_[i];
                    float wPrev = 1.0f - wIn;
                    for (uint32_t c = 0; c < channels_; ++c) {
                        outBuf[outStart + i * channels_ + c] =
                            prevTail_[i * channels_ + c] * wPrev +
                            src[i * channels_ + c] * wIn;
                    }
                }
            }

            // Save second half of picked window as next overlap tail
            const float* tailSrc = inBuf_.data() + (pick + overlapFrames_) * channels_;
            std::memcpy(prevTail_.data(), tailSrc, overlapFrames_ * channels_ * sizeof(float));
            hasPrev_ = true;

            fracInPos_ += static_cast<double>(overlapFrames_) * static_cast<double>(speed);
            size_t drop = static_cast<size_t>(fracInPos_);
            if (drop > 0) {
                size_t avail = AvailableInputFrames();
                if (drop > avail) drop = avail;
                inBuf_.erase(inBuf_.begin(), inBuf_.begin() + drop * channels_);
                fracInPos_ -= static_cast<double>(drop);
                consumedTotal += drop;
            }
        }
        return consumedTotal;
    }

    size_t Flush(std::vector<float>& outBuf) {
        size_t avail = AvailableInputFrames();
        if (avail > 0) {
            outBuf.insert(outBuf.end(), inBuf_.begin(), inBuf_.end());
            inBuf_.clear();
        }
        hasPrev_ = false;
        fracInPos_ = 0.0;
        return avail;
    }

private:
    uint32_t sampleRate_ = 48000;
    uint32_t channels_ = 2;
    uint32_t winFrames_ = 1200;
    uint32_t overlapFrames_ = 600;
    uint32_t searchFrames_ = 400;
    std::vector<float> hann_;
    std::vector<float> inBuf_;
    std::vector<float> prevTail_;
    bool hasPrev_ = false;
    double fracInPos_ = 0.0;
};

void Radix2Fft(float* re, float* im, int n) {
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        float ang = -2.0f * kPi / static_cast<float>(len);
        float wlenRe = std::cos(ang);
        float wlenIm = std::sin(ang);
        for (int i = 0; i < n; i += len) {
            float wRe = 1.0f;
            float wIm = 0.0f;
            int half = len >> 1;
            for (int j = 0; j < half; ++j) {
                float uRe = re[i + j];
                float uIm = im[i + j];
                float vRe = re[i + j + half] * wRe - im[i + j + half] * wIm;
                float vIm = re[i + j + half] * wIm + im[i + j + half] * wRe;
                re[i + j] = uRe + vRe;
                im[i + j] = uIm + vIm;
                re[i + j + half] = uRe - vRe;
                im[i + j + half] = uIm - vIm;
                float nextRe = wRe * wlenRe - wIm * wlenIm;
                wIm = wRe * wlenIm + wIm * wlenRe;
                wRe = nextRe;
            }
        }
    }
}

bool ConfigureSourceReader(
    const std::wstring& filePath,
    ComPtr<IMFSourceReader>& outReader,
    TrackInfo& outInfo,
    uint32_t& outSrcChannels,
    std::wstring& outErr) {
    ComPtr<IMFSourceReader> reader;
    HRESULT hr = MFCreateSourceReaderFromURL(filePath.c_str(), nullptr, &reader);
    if (FAILED(hr) || !reader) {
        outErr = L"无法打开音频文件或不支持该格式";
        return false;
    }

    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    hr = reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), TRUE);
    if (FAILED(hr)) {
        outErr = L"文件中未找到音频流";
        return false;
    }

    // Native metadata before configuring PCM output
    outInfo = TrackInfo{};
    outInfo.filePath = filePath;
    outInfo.fileName = GetFileNameOnly(filePath);
    outInfo.title = StripExtension(outInfo.fileName);

    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(filePath.c_str(), GetFileExInfoStandard, &fad)) {
        outInfo.fileSize = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
    }

    std::wstring ext = GetExtensionLower(filePath);
    ComPtr<IMFMediaType> nativeType;
    if (SUCCEEDED(reader->GetNativeMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0, &nativeType)) && nativeType) {
        GUID sub = GUID_NULL;
        nativeType->GetGUID(MF_MT_SUBTYPE, &sub);
        outInfo.codecName = SubtypeToCodecName(sub, ext);
        UINT32 avgBytes = 0;
        if (SUCCEEDED(nativeType->GetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &avgBytes))) {
            outInfo.bitrateBps = avgBytes * 8;
        }
    } else {
        outInfo.codecName = SubtypeToCodecName(GUID_NULL, ext);
    }

    // Request 32-bit float PCM from Media Foundation
    ComPtr<IMFMediaType> pcmType;
    hr = MFCreateMediaType(&pcmType);
    if (FAILED(hr)) {
        outErr = L"Media Foundation 初始化失败";
        return false;
    }
    pcmType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    pcmType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);

    hr = reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), nullptr, pcmType.Get());
    if (FAILED(hr)) {
        outErr = L"无法解码该音频流";
        return false;
    }

    ComPtr<IMFMediaType> actualType;
    hr = reader->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), &actualType);
    if (FAILED(hr) || !actualType) {
        outErr = L"无法获取解码参数";
        return false;
    }

    UINT32 sr = 48000, ch = 2;
    actualType->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr);
    actualType->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
    outInfo.sampleRate = sr ? sr : 48000;
    outSrcChannels = ch ? ch : 2;
    outInfo.channels = outSrcChannels;

    PROPVARIANT var{};
    PropVariantInit(&var);
    if (SUCCEEDED(reader->GetPresentationAttribute(
            static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &var))) {
        if (var.vt == VT_UI8) {
            outInfo.durationSec = static_cast<double>(var.uhVal.QuadPart) / 10000000.0;
        } else if (var.vt == VT_I8) {
            outInfo.durationSec = static_cast<double>(var.hVal.QuadPart) / 10000000.0;
        }
    }
    PropVariantClear(&var);

    if (outInfo.bitrateBps == 0 && outInfo.durationSec > 0.2 && outInfo.fileSize > 0) {
        outInfo.bitrateBps = static_cast<uint32_t>((static_cast<double>(outInfo.fileSize) * 8.0) / outInfo.durationSec);
    }

    ReadShellMetadata(filePath, outInfo);
    outInfo.coverArtBytes = ExtractEmbeddedCoverArt(filePath);

    outReader = reader;
    return true;
}

} // namespace

bool IsSupportedAudioFile(const std::wstring& path) {
    static const wchar_t* kExts[] = {
        L".mp3", L".wav", L".flac", L".m4a", L".aac", L".wma",
        L".ogg", L".opus", L".aif", L".aiff", L".adts", L".amr",
        L".m4b", L".mp4", L".webm", L".mkv", L".asf", L".3gp"
    };
    std::wstring ext = GetExtensionLower(path);
    for (const wchar_t* e : kExts) {
        if (ext == e) return true;
    }
    return false;
}

std::vector<uint8_t> ExtractEmbeddedCoverArt(const std::wstring& filePath) {
    HANDLE hFile = CreateFileW(filePath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return {};

    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(hFile, &sz) || sz.QuadPart <= 16) {
        CloseHandle(hFile);
        return {};
    }

    // Read up to first 4 MB (covers almost all embedded cover art headers without reading giant files)
    const size_t maxRead = static_cast<size_t>(std::min<LONGLONG>(sz.QuadPart, 4LL * 1024 * 1024));
    std::vector<uint8_t> buf(maxRead);
    DWORD bytesRead = 0;
    BOOL ok = ReadFile(hFile, buf.data(), static_cast<DWORD>(maxRead), &bytesRead, nullptr);
    CloseHandle(hFile);
    if (!ok || bytesRead < 16) return {};
    buf.resize(bytesRead);

    if (std::memcmp(buf.data(), "ID3", 3) == 0) {
        return ExtractId3Cover(buf);
    }
    if (std::memcmp(buf.data(), "fLaC", 4) == 0) {
        return ExtractFlacCover(buf);
    }
    if (buf.size() >= 12 && std::memcmp(buf.data() + 4, "ftyp", 4) == 0) {
        return FindMp4Covr(buf.data(), buf.size());
    }
    return {};
}

struct AudioEngine::Impl {
    HWND notifyHwnd = nullptr;
    UINT trackEndedMsg = 0;

    std::atomic<bool> running{false};
    std::atomic<int> state{static_cast<int>(PlayState::Stopped)};
    std::atomic<float> volume{0.85f};
    std::atomic<bool> muted{false};
    std::atomic<float> speed{1.0f};
    std::atomic<double> positionSec{0.0};
    std::atomic<double> durationSec{0.0};

    mutable std::mutex mutex;
    std::condition_variable cv;

    // Pending commands from UI thread
    bool hasLoadCmd = false;
    std::wstring loadPath;
    bool loadAutoPlay = true;
    bool hasCloseCmd = false;
    bool hasSeekCmd = false;
    double seekTargetSec = 0.0;
    bool hasPlayToggle = false;
    PlayState requestedState = PlayState::Stopped;

    bool loadDone = false;
    bool loadOk = false;
    bool closeDone = false;
    std::condition_variable loadCv;

    TrackInfo trackInfo;
    std::wstring lastError;

    // Spectrum ring buffer
    std::mutex specMutex;
    std::array<float, kFftSize> monoRing{};
    size_t ringWrite = 0;
    std::array<float, kSpectrumBars> smoothBars{};

    std::thread worker;

    void PushSpectrumSamples(const float* pcm, size_t frames, uint32_t channels) {
        std::lock_guard<std::mutex> lock(specMutex);
        for (size_t i = 0; i < frames; ++i) {
            float mono = (channels >= 2)
                             ? 0.5f * (pcm[i * channels] + pcm[i * channels + 1])
                             : pcm[i * channels];
            monoRing[ringWrite] = mono;
            ringWrite = (ringWrite + 1) & (kFftSize - 1);
        }
    }

    void ClearSpectrumRing() {
        std::lock_guard<std::mutex> lock(specMutex);
        monoRing.fill(0.0f);
    }

    void WorkerLoop() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        MFStartup(MF_VERSION, MFSTARTUP_LITE);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

        ComPtr<IMFSourceReader> reader;
        ComPtr<IMMDeviceEnumerator> devEnum;
        ComPtr<IMMDevice> device;
        ComPtr<IAudioClient> audioClient;
        ComPtr<IAudioRenderClient> renderClient;

        UINT32 wasapiBufFrames = 0;
        uint32_t sampleRate = 48000;
        uint32_t srcChannels = 2;
        uint32_t outChannels = 2;
        bool wasapiStarted = false;
        bool eofReached = false;
        bool eosNotified = false;
        bool needFirstTimestamp = false;
        double currentPosSec = 0.0;
        float currentGain = 0.0f;

        std::vector<float> readyPcm;
        size_t readyOffset = 0; // in float elements
        WsolaStretcher stretcher;

        auto releaseWasapi = [&]() {
            if (audioClient && wasapiStarted) {
                audioClient->Stop();
                wasapiStarted = false;
            }
            renderClient.Reset();
            audioClient.Reset();
            device.Reset();
            wasapiBufFrames = 0;
        };

        auto initWasapi = [&](uint32_t sr, uint32_t ch) -> bool {
            releaseWasapi();
            if (!devEnum) {
                if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devEnum)))) {
                    return false;
                }
            }
            if (FAILED(devEnum->GetDefaultAudioEndpoint(eRender, eConsole, &device)) || !device) {
                return false;
            }
            if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(audioClient.GetAddressOf())))) {
                return false;
            }

            WAVEFORMATEXTENSIBLE wf{};
            wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
            wf.Format.nChannels = static_cast<WORD>(ch);
            wf.Format.nSamplesPerSec = sr;
            wf.Format.wBitsPerSample = 32;
            wf.Format.nBlockAlign = static_cast<WORD>(ch * sizeof(float));
            wf.Format.nAvgBytesPerSec = sr * wf.Format.nBlockAlign;
            wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
            wf.Samples.wValidBitsPerSample = 32;
            wf.dwChannelMask = (ch == 1) ? SPEAKER_FRONT_CENTER : (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT);
            wf.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;

            constexpr REFERENCE_TIME kBufDur = 600000; // 60 ms
            DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            HRESULT hr = audioClient->Initialize(
                AUDCLNT_SHAREMODE_SHARED, flags, kBufDur, 0,
                reinterpret_cast<WAVEFORMATEX*>(&wf), nullptr);
            if (FAILED(hr)) {
                return false;
            }
            if (FAILED(audioClient->GetBufferSize(&wasapiBufFrames))) {
                releaseWasapi();
                return false;
            }
            if (FAILED(audioClient->GetService(IID_PPV_ARGS(&renderClient)))) {
                releaseWasapi();
                return false;
            }
            return true;
        };

        auto readOneMfSample = [&]() -> bool {
            if (!reader || eofReached) return false;
            DWORD streamIdx = 0;
            DWORD flags = 0;
            LONGLONG timestamp = 0;
            ComPtr<IMFSample> sample;
            HRESULT hr = reader->ReadSample(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                0, &streamIdx, &flags, &timestamp, &sample);
            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
                eofReached = true;
                return false;
            }
            if (!sample) return true;

            if (needFirstTimestamp && timestamp >= 0) {
                currentPosSec = static_cast<double>(timestamp) / 10000000.0;
                positionSec.store(currentPosSec, std::memory_order_relaxed);
                needFirstTimestamp = false;
            }

            ComPtr<IMFMediaBuffer> buf;
            if (FAILED(sample->ConvertToContiguousBuffer(&buf)) || !buf) return true;
            BYTE* ptr = nullptr;
            DWORD curLen = 0;
            if (SUCCEEDED(buf->Lock(&ptr, nullptr, &curLen)) && ptr && curLen > 0) {
                size_t totalFloats = curLen / sizeof(float);
                size_t frames = totalFloats / srcChannels;
                const float* fptr = reinterpret_cast<const float*>(ptr);

                if (srcChannels == outChannels) {
                    stretcher.PushInput(fptr, frames);
                } else {
                    // Downmix multi-channel (e.g. 5.1) cleanly to stereo
                    std::vector<float> stereo(frames * 2);
                    for (size_t i = 0; i < frames; ++i) {
                        const float* f = fptr + i * srcChannels;
                        float l = f[0];
                        float r = (srcChannels > 1) ? f[1] : f[0];
                        if (srcChannels >= 3) {
                            float c = f[2] * 0.707f;
                            l += c;
                            r += c;
                        }
                        if (srcChannels >= 6) {
                            l += f[4] * 0.5f;
                            r += f[5] * 0.5f;
                        }
                        stereo[i * 2] = std::clamp(l, -1.0f, 1.0f);
                        stereo[i * 2 + 1] = std::clamp(r, -1.0f, 1.0f);
                    }
                    stretcher.PushInput(stereo.data(), frames);
                }
                buf->Unlock();
            }
            return true;
        };

        while (running.load(std::memory_order_acquire)) {
            bool doLoad = false;
            std::wstring pathToLoad;
            bool autoPlay = true;
            bool doClose = false;
            bool doSeek = false;
            double seekSec = 0.0;
            bool doPlayState = false;
            PlayState targetState = PlayState::Stopped;

            {
                std::unique_lock<std::mutex> lock(mutex);
                bool isPlaying = (state.load(std::memory_order_relaxed) == static_cast<int>(PlayState::Playing));
                if (!hasLoadCmd && !hasCloseCmd && !hasSeekCmd && !hasPlayToggle && !isPlaying) {
                    cv.wait_for(lock, std::chrono::milliseconds(50));
                }
                if (hasCloseCmd) {
                    doClose = true;
                    hasCloseCmd = false;
                }
                if (hasLoadCmd) {
                    doLoad = true;
                    pathToLoad = loadPath;
                    autoPlay = loadAutoPlay;
                    hasLoadCmd = false;
                }
                if (hasSeekCmd) {
                    doSeek = true;
                    seekSec = seekTargetSec;
                    hasSeekCmd = false;
                }
                if (hasPlayToggle) {
                    doPlayState = true;
                    targetState = requestedState;
                    hasPlayToggle = false;
                }
            }

            if (doClose) {
                releaseWasapi();
                reader.Reset();
                readyPcm.clear();
                readyOffset = 0;
                stretcher.Reset();
                ClearSpectrumRing();
                state.store(static_cast<int>(PlayState::Stopped), std::memory_order_release);
                positionSec.store(0.0, std::memory_order_relaxed);
                durationSec.store(0.0, std::memory_order_relaxed);
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    trackInfo = TrackInfo{};
                    closeDone = true;
                }
                loadCv.notify_all();
                continue;
            }

            if (doLoad) {
                releaseWasapi();
                reader.Reset();
                readyPcm.clear();
                readyOffset = 0;
                stretcher.Reset();
                ClearSpectrumRing();
                eofReached = false;
                eosNotified = false;
                needFirstTimestamp = false;
                currentPosSec = 0.0;
                currentGain = 0.0f;

                TrackInfo newInfo;
                uint32_t newSrcCh = 2;
                std::wstring err;
                ComPtr<IMFSourceReader> newReader;
                bool ok = ConfigureSourceReader(pathToLoad, newReader, newInfo, newSrcCh, err);

                if (ok) {
                    sampleRate = newInfo.sampleRate;
                    srcChannels = newSrcCh;
                    outChannels = (srcChannels == 1) ? 1 : 2;
                    stretcher.Configure(sampleRate, outChannels);
                    if (!initWasapi(sampleRate, outChannels)) {
                        err = L"未检测到可用的音频输出设备";
                        ok = false;
                        newReader.Reset();
                    }
                }

                if (ok) {
                    reader = newReader;
                    durationSec.store(newInfo.durationSec, std::memory_order_relaxed);
                    positionSec.store(0.0, std::memory_order_relaxed);
                    if (autoPlay) {
                        audioClient->Start();
                        wasapiStarted = true;
                        state.store(static_cast<int>(PlayState::Playing), std::memory_order_release);
                    } else {
                        state.store(static_cast<int>(PlayState::Paused), std::memory_order_release);
                    }
                    std::lock_guard<std::mutex> lock(mutex);
                    trackInfo = std::move(newInfo);
                    lastError.clear();
                    loadOk = true;
                    loadDone = true;
                } else {
                    state.store(static_cast<int>(PlayState::Stopped), std::memory_order_release);
                    durationSec.store(0.0, std::memory_order_relaxed);
                    positionSec.store(0.0, std::memory_order_relaxed);
                    std::lock_guard<std::mutex> lock(mutex);
                    lastError = err;
                    loadOk = false;
                    loadDone = true;
                }
                loadCv.notify_all();
                continue;
            }

            if (doSeek && reader) {
                double dur = durationSec.load(std::memory_order_relaxed);
                double clamped = std::clamp(seekSec, 0.0, std::max(0.0, dur));
                PROPVARIANT pv{};
                PropVariantInit(&pv);
                pv.vt = VT_I8;
                pv.hVal.QuadPart = static_cast<LONGLONG>(clamped * 10000000.0);

                if (audioClient) {
                    if (wasapiStarted) {
                        audioClient->Stop();
                        wasapiStarted = false;
                    }
                    audioClient->Reset();
                }

                if (SUCCEEDED(reader->SetCurrentPosition(GUID_NULL, pv))) {
                    readyPcm.clear();
                    readyOffset = 0;
                    stretcher.Reset();
                    eofReached = false;
                    eosNotified = false;
                    currentPosSec = clamped;
                    positionSec.store(clamped, std::memory_order_relaxed);
                    needFirstTimestamp = true;
                    currentGain = 0.0f; // smooth fade-in after seek
                }
                PropVariantClear(&pv);

                if (state.load(std::memory_order_relaxed) == static_cast<int>(PlayState::Playing) && audioClient) {
                    audioClient->Start();
                    wasapiStarted = true;
                }
            }

            if (doPlayState && reader && audioClient) {
                if (targetState == PlayState::Playing) {
                    if (eofReached && readyOffset >= readyPcm.size()) {
                        // Replay from start
                        PROPVARIANT pv{};
                        PropVariantInit(&pv);
                        pv.vt = VT_I8;
                        pv.hVal.QuadPart = 0;
                        audioClient->Stop();
                        wasapiStarted = false;
                        audioClient->Reset();
                        reader->SetCurrentPosition(GUID_NULL, pv);
                        PropVariantClear(&pv);
                        readyPcm.clear();
                        readyOffset = 0;
                        stretcher.Reset();
                        eofReached = false;
                        eosNotified = false;
                        currentPosSec = 0.0;
                        positionSec.store(0.0, std::memory_order_relaxed);
                    }
                    currentGain = 0.0f;
                    if (!wasapiStarted) {
                        audioClient->Start();
                        wasapiStarted = true;
                    }
                    state.store(static_cast<int>(PlayState::Playing), std::memory_order_release);
                } else if (targetState == PlayState::Paused) {
                    if (wasapiStarted) {
                        audioClient->Stop();
                        wasapiStarted = false;
                    }
                    state.store(static_cast<int>(PlayState::Paused), std::memory_order_release);
                }
            }

            if (state.load(std::memory_order_relaxed) != static_cast<int>(PlayState::Playing) || !reader || !audioClient || !renderClient) {
                continue;
            }

            UINT32 padding = 0;
            HRESULT hr = audioClient->GetCurrentPadding(&padding);
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
                // Audio device switched (headphones plugged/unplugged) - reconnect seamlessly!
                if (initWasapi(sampleRate, outChannels)) {
                    audioClient->Start();
                    wasapiStarted = true;
                    currentGain = 0.0f;
                } else {
                    state.store(static_cast<int>(PlayState::Paused), std::memory_order_release);
                }
                continue;
            }
            if (FAILED(hr)) {
                Sleep(10);
                continue;
            }

            UINT32 availFrames = (wasapiBufFrames > padding) ? (wasapiBufFrames - padding) : 0;
            if (availFrames < wasapiBufFrames / 4 && !eofReached) {
                Sleep(6);
                continue;
            }

            float spd = speed.load(std::memory_order_relaxed);
            while (((readyPcm.size() - readyOffset) / outChannels) < availFrames && !eofReached) {
                if (readyOffset > 0 && readyOffset >= readyPcm.size()) {
                    readyPcm.clear();
                    readyOffset = 0;
                } else if (readyOffset > 16384) {
                    readyPcm.erase(readyPcm.begin(), readyPcm.begin() + readyOffset);
                    readyOffset = 0;
                }

                if (!readOneMfSample()) {
                    stretcher.Flush(readyPcm);
                    break;
                }
                stretcher.Process(spd, readyPcm);
            }

            size_t readyFrames = (readyPcm.size() - readyOffset) / outChannels;
            if (readyFrames == 0 && eofReached) {
                // Wait until WASAPI drains remaining buffered audio
                if (padding == 0) {
                    if (wasapiStarted) {
                        audioClient->Stop();
                        wasapiStarted = false;
                    }
                    double dur = durationSec.load(std::memory_order_relaxed);
                    if (dur > 0.0) {
                        currentPosSec = dur;
                        positionSec.store(dur, std::memory_order_relaxed);
                    }
                    state.store(static_cast<int>(PlayState::Stopped), std::memory_order_release);
                    ClearSpectrumRing();
                    if (!eosNotified && notifyHwnd && trackEndedMsg) {
                        eosNotified = true;
                        PostMessageW(notifyHwnd, trackEndedMsg, 0, 0);
                    }
                } else {
                    Sleep(8);
                }
                continue;
            }

            UINT32 toWrite = static_cast<UINT32>(std::min<size_t>(availFrames, readyFrames));
            if (toWrite > 0) {
                BYTE* dstBytes = nullptr;
                hr = renderClient->GetBuffer(toWrite, &dstBytes);
                if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
                    initWasapi(sampleRate, outChannels);
                    if (audioClient) {
                        audioClient->Start();
                        wasapiStarted = true;
                    }
                    continue;
                }
                if (SUCCEEDED(hr) && dstBytes) {
                    float* dst = reinterpret_cast<float*>(dstBytes);
                    const float* src = readyPcm.data() + readyOffset;

                    float vol = volume.load(std::memory_order_relaxed);
                    bool isMuted = muted.load(std::memory_order_relaxed);
                    float targetGain = isMuted ? 0.0f : std::pow(std::clamp(vol, 0.0f, 1.0f), 1.8f);
                    const float gainStep = 1.0f / std::max(1.0f, static_cast<float>(sampleRate) * 0.006f);

                    for (UINT32 i = 0; i < toWrite; ++i) {
                        if (currentGain < targetGain) {
                            currentGain = std::min(targetGain, currentGain + gainStep);
                        } else if (currentGain > targetGain) {
                            currentGain = std::max(targetGain, currentGain - gainStep);
                        }
                        for (uint32_t c = 0; c < outChannels; ++c) {
                            dst[i * outChannels + c] = std::clamp(src[i * outChannels + c] * currentGain, -1.0f, 1.0f);
                        }
                    }

                    PushSpectrumSamples(src, toWrite, outChannels);
                    renderClient->ReleaseBuffer(toWrite, 0);

                    readyOffset += toWrite * outChannels;
                    currentPosSec += (static_cast<double>(toWrite) / static_cast<double>(sampleRate)) * static_cast<double>(spd);
                    double dur = durationSec.load(std::memory_order_relaxed);
                    if (dur > 0.0 && currentPosSec > dur) currentPosSec = dur;
                    positionSec.store(currentPosSec, std::memory_order_relaxed);
                }
            }
            Sleep(5);
        }

        releaseWasapi();
        reader.Reset();
        devEnum.Reset();
        MFShutdown();
        CoUninitialize();
    }
};

AudioEngine::AudioEngine() : impl_(new Impl()) {}

AudioEngine::~AudioEngine() {
    Shutdown();
    delete impl_;
}

bool AudioEngine::Initialize(HWND notifyHwnd, UINT trackEndedMsg) {
    if (impl_->running.load()) return true;
    impl_->notifyHwnd = notifyHwnd;
    impl_->trackEndedMsg = trackEndedMsg;
    impl_->running.store(true, std::memory_order_release);
    impl_->worker = std::thread([this]() { impl_->WorkerLoop(); });
    return true;
}

void AudioEngine::Shutdown() {
    if (!impl_->running.exchange(false)) return;
    impl_->cv.notify_all();
    if (impl_->worker.joinable()) {
        impl_->worker.join();
    }
}

bool AudioEngine::LoadFile(const std::wstring& filePath, bool autoPlay) {
    std::unique_lock<std::mutex> lock(impl_->mutex);
    impl_->loadPath = filePath;
    impl_->loadAutoPlay = autoPlay;
    impl_->hasLoadCmd = true;
    impl_->hasCloseCmd = false;
    impl_->hasSeekCmd = false;
    impl_->hasPlayToggle = false;
    impl_->loadDone = false;
    impl_->loadOk = false;
    impl_->cv.notify_all();

    impl_->loadCv.wait(lock, [this]() { return impl_->loadDone || !impl_->running.load(); });
    return impl_->loadOk;
}

void AudioEngine::StopAndClose() {
    std::unique_lock<std::mutex> lock(impl_->mutex);
    impl_->hasCloseCmd = true;
    impl_->hasLoadCmd = false;
    impl_->hasSeekCmd = false;
    impl_->hasPlayToggle = false;
    impl_->closeDone = false;
    impl_->cv.notify_all();
    impl_->loadCv.wait(lock, [this]() { return impl_->closeDone || !impl_->running.load(); });
}

void AudioEngine::Play() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->hasPlayToggle = true;
    impl_->requestedState = PlayState::Playing;
    impl_->cv.notify_all();
}

void AudioEngine::Pause() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->hasPlayToggle = true;
    impl_->requestedState = PlayState::Paused;
    impl_->cv.notify_all();
}

void AudioEngine::TogglePlayPause() {
    if (GetState() == PlayState::Playing) Pause();
    else Play();
}

void AudioEngine::Seek(double seconds) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->hasSeekCmd = true;
    impl_->seekTargetSec = std::max(0.0, seconds);
    impl_->cv.notify_all();
}

void AudioEngine::SeekRelative(double deltaSeconds) {
    double cur = GetPositionSec();
    double dur = GetDurationSec();
    double target = std::clamp(cur + deltaSeconds, 0.0, std::max(0.0, dur));
    Seek(target);
}

void AudioEngine::SetVolume(float vol01) {
    impl_->volume.store(std::clamp(vol01, 0.0f, 1.0f), std::memory_order_relaxed);
}

float AudioEngine::GetVolume() const {
    return impl_->volume.load(std::memory_order_relaxed);
}

void AudioEngine::SetMuted(bool muted) {
    impl_->muted.store(muted, std::memory_order_relaxed);
}

bool AudioEngine::IsMuted() const {
    return impl_->muted.load(std::memory_order_relaxed);
}

void AudioEngine::ToggleMute() {
    impl_->muted.store(!impl_->muted.load(std::memory_order_relaxed), std::memory_order_relaxed);
}

void AudioEngine::SetSpeed(float speed) {
    impl_->speed.store(std::clamp(speed, 0.5f, 2.0f), std::memory_order_relaxed);
}

float AudioEngine::GetSpeed() const {
    return impl_->speed.load(std::memory_order_relaxed);
}

PlayState AudioEngine::GetState() const {
    return static_cast<PlayState>(impl_->state.load(std::memory_order_acquire));
}

double AudioEngine::GetPositionSec() const {
    return impl_->positionSec.load(std::memory_order_relaxed);
}

double AudioEngine::GetDurationSec() const {
    return impl_->durationSec.load(std::memory_order_relaxed);
}

TrackInfo AudioEngine::GetTrackInfo() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->trackInfo;
}

std::wstring AudioEngine::GetLastError() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->lastError;
}

void AudioEngine::GetSpectrum(float outBars[kSpectrumBars]) {
    const bool playing = (GetState() == PlayState::Playing);
    if (!playing) {
        std::lock_guard<std::mutex> lock(impl_->specMutex);
        for (int i = 0; i < kSpectrumBars; ++i) {
            impl_->smoothBars[i] *= 0.84f;
            if (impl_->smoothBars[i] < 0.004f) impl_->smoothBars[i] = 0.0f;
            outBars[i] = impl_->smoothBars[i];
        }
        return;
    }

    float re[kFftSize];
    float im[kFftSize];
    {
        std::lock_guard<std::mutex> lock(impl_->specMutex);
        size_t pos = impl_->ringWrite;
        for (int i = 0; i < kFftSize; ++i) {
            float hann = 0.5f * (1.0f - std::cos(2.0f * kPi * static_cast<float>(i) / static_cast<float>(kFftSize - 1)));
            re[i] = impl_->monoRing[(pos + i) & (kFftSize - 1)] * hann;
            im[i] = 0.0f;
        }
    }

    Radix2Fft(re, im, kFftSize);

    // Map bins 1..(kFftSize/2 - 1) logarithmically into kSpectrumBars bars
    constexpr int maxBin = kFftSize / 2 - 1;
    std::lock_guard<std::mutex> lock(impl_->specMutex);
    for (int b = 0; b < kSpectrumBars; ++b) {
        float t0 = static_cast<float>(b) / static_cast<float>(kSpectrumBars);
        float t1 = static_cast<float>(b + 1) / static_cast<float>(kSpectrumBars);
        int bin0 = static_cast<int>(std::floor(std::pow(static_cast<float>(maxBin), t0)));
        int bin1 = static_cast<int>(std::ceil(std::pow(static_cast<float>(maxBin), t1)));
        bin0 = std::clamp(bin0, 1, maxBin);
        bin1 = std::clamp(std::max(bin1, bin0 + 1), bin0 + 1, maxBin + 1);

        float peak = 0.0f;
        for (int k = bin0; k < bin1; ++k) {
            float mag = std::sqrt(re[k] * re[k] + im[k] * im[k]) / (kFftSize * 0.25f);
            if (mag > peak) peak = mag;
        }
        // Subtle high-frequency tilt compensation + dB compression
        float tilted = peak * (1.0f + 0.85f * t0);
        float db = 20.0f * std::log10(tilted + 1e-5f);
        float norm = std::clamp((db + 52.0f) / 48.0f, 0.0f, 1.0f);

        float prev = impl_->smoothBars[b];
        float smoothed = (norm > prev) ? (prev * 0.35f + norm * 0.65f) : (prev * 0.80f + norm * 0.20f);
        impl_->smoothBars[b] = smoothed;
        outBars[b] = smoothed;
    }
}

bool AudioEngine::ProbeAudioFile(const std::wstring& filePath, TrackInfo& outInfo, uint32_t& outDecodedFrames) {
    outDecodedFrames = 0;
    HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool didCo = SUCCEEDED(coHr);
    HRESULT mfHr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    bool didMf = SUCCEEDED(mfHr);

    bool ok = false;
    {
        ComPtr<IMFSourceReader> reader;
        uint32_t srcCh = 2;
        std::wstring err;
        if (ConfigureSourceReader(filePath, reader, outInfo, srcCh, err) && reader) {
            ok = true;
            for (int iter = 0; iter < 8; ++iter) {
                DWORD idx = 0, flags = 0;
                LONGLONG ts = 0;
                ComPtr<IMFSample> sample;
                if (FAILED(reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0, &idx, &flags, &ts, &sample))) break;
                if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
                if (!sample) continue;
                ComPtr<IMFMediaBuffer> buf;
                if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
                    DWORD curLen = 0;
                    if (SUCCEEDED(buf->GetCurrentLength(&curLen)) && srcCh > 0) {
                        outDecodedFrames += curLen / (sizeof(float) * srcCh);
                    }
                }
            }
        }
    }

    if (didMf) MFShutdown();
    if (didCo) CoUninitialize();
    return ok;
}
