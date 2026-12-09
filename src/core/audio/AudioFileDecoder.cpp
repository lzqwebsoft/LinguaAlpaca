#pragma execution_character_set("utf-8")
#include "AudioFileDecoder.hpp"
#include "core/Logger.hpp"
#include "engine/SenseVoiceAsrEngine.hpp"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>

#ifdef __APPLE__
#include <AudioToolbox/AudioToolbox.h>
#include <CoreFoundation/CoreFoundation.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wrl/client.h>
#include <wx/string.h>
#endif

namespace LinguaAlpaca {

namespace {

uint16_t ReadLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t ReadLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

} // namespace

DecodedAudio AudioFileDecoder::DecodeWavFallback(const std::string& filePath) {
    DecodedAudio res;
    std::ifstream ifs(std::filesystem::u8path(filePath), std::ios::binary);
    if (!ifs.is_open()) {
        res.error = "Failed to open audio file: " + filePath;
        return res;
    }

    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(ifs)),
                               std::istreambuf_iterator<char>());
    if (bytes.size() < 44 || std::memcmp(bytes.data(), "RIFF", 4) != 0 ||
        std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
        res.error = "Not a valid RIFF/WAVE file";
        return res;
    }

    uint16_t audioFormat = 0;
    uint16_t numChannels = 0;
    uint32_t sampleRate = 0;
    uint16_t bitsPerSample = 0;
    const uint8_t* dataPtr = nullptr;
    uint32_t dataSize = 0;

    size_t offset = 12;
    while (offset + 8 <= bytes.size()) {
        const uint8_t* hdr = bytes.data() + offset;
        uint32_t chunkSize = ReadLe32(hdr + 4);
        offset += 8;
        if (offset + chunkSize > bytes.size()) {
            chunkSize = static_cast<uint32_t>(bytes.size() - offset);
        }

        if (std::memcmp(hdr, "fmt ", 4) == 0 && chunkSize >= 16) {
            audioFormat = ReadLe16(bytes.data() + offset);
            numChannels = ReadLe16(bytes.data() + offset + 2);
            sampleRate = ReadLe32(bytes.data() + offset + 4);
            bitsPerSample = ReadLe16(bytes.data() + offset + 14);
        } else if (std::memcmp(hdr, "data", 4) == 0) {
            dataPtr = bytes.data() + offset;
            dataSize = chunkSize;
        }
        offset += chunkSize + (chunkSize & 1u);
    }

    if (!dataPtr || dataSize == 0 || numChannels == 0 || sampleRate == 0) {
        res.error = "Incomplete WAV header or empty audio data";
        return res;
    }

    std::vector<float> mono;
    if (audioFormat == 1 && bitsPerSample == 16) {
        size_t totalFrames = dataSize / (numChannels * sizeof(int16_t));
        mono.resize(totalFrames);
        const int16_t* samples = reinterpret_cast<const int16_t*>(dataPtr);
        for (size_t i = 0; i < totalFrames; ++i) {
            float sum = 0.0f;
            for (uint16_t ch = 0; ch < numChannels; ++ch) {
                sum += static_cast<float>(samples[i * numChannels + ch]) / 32768.0f;
            }
            mono[i] = sum / static_cast<float>(numChannels);
        }
    } else if (audioFormat == 3 && bitsPerSample == 32) {
        size_t totalFrames = dataSize / (numChannels * sizeof(float));
        mono.resize(totalFrames);
        const float* samples = reinterpret_cast<const float*>(dataPtr);
        for (size_t i = 0; i < totalFrames; ++i) {
            float sum = 0.0f;
            for (uint16_t ch = 0; ch < numChannels; ++ch) {
                sum += samples[i * numChannels + ch];
            }
            mono[i] = std::clamp(sum / static_cast<float>(numChannels), -1.0f, 1.0f);
        }
    } else {
        res.error = "Unsupported WAV encoding (expected PCM16 or Float32)";
        return res;
    }

    res.pcm16k = (sampleRate == 16000)
        ? std::move(mono)
        : SenseVoiceAsrEngine::ResampleTo16k(mono.data(), mono.size(), static_cast<int>(sampleRate));
    res.sampleRate = 16000;
    res.durationMs = static_cast<int64_t>((res.pcm16k.size() * 1000ULL) / 16000ULL);
    res.success = !res.pcm16k.empty();
    if (!res.success) {
        res.error = "Decoded audio buffer is empty";
    }
    return res;
}

#ifdef __APPLE__

DecodedAudio AudioFileDecoder::DecodeTo16kMono(const std::string& filePath) {
    DecodedAudio res;
    namespace fs = std::filesystem;
    std::error_code ec;
    if (filePath.empty() || !fs::is_regular_file(fs::u8path(filePath), ec)) {
        res.error = "Audio file not found: " + filePath;
        return res;
    }

    CFStringRef cfPath = CFStringCreateWithCString(kCFAllocatorDefault, filePath.c_str(), kCFStringEncodingUTF8);
    if (!cfPath) {
        return DecodeWavFallback(filePath);
    }
    CFURLRef fileUrl = CFURLCreateWithFileSystemPath(kCFAllocatorDefault, cfPath, kCFURLPOSIXPathStyle, false);
    CFRelease(cfPath);
    if (!fileUrl) {
        return DecodeWavFallback(filePath);
    }

    ExtAudioFileRef extFile = nullptr;
    OSStatus status = ExtAudioFileOpenURL(fileUrl, &extFile);
    CFRelease(fileUrl);
    if (status != noErr || !extFile) {
        LOG_WARN("AudioFileDecoder", "ExtAudioFileOpenURL failed (" + std::to_string(status) + "), trying WAV fallback.");
        auto fb = DecodeWavFallback(filePath);
        if (fb.success) return fb;
        res.error = "Failed to open audio file via AudioToolbox (code " + std::to_string(status) + ")";
        return res;
    }

    // 目标输出格式：16kHz 单声道 Float32 PCM
    AudioStreamBasicDescription outFmt{};
    outFmt.mSampleRate = 16000.0;
    outFmt.mFormatID = kAudioFormatLinearPCM;
    outFmt.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    outFmt.mBitsPerChannel = 32;
    outFmt.mChannelsPerFrame = 1;
    outFmt.mBytesPerFrame = sizeof(float);
    outFmt.mFramesPerPacket = 1;
    outFmt.mBytesPerPacket = sizeof(float);

    status = ExtAudioFileSetProperty(extFile,
                                     kExtAudioFileProperty_ClientDataFormat,
                                     sizeof(outFmt),
                                     &outFmt);
    if (status != noErr) {
        ExtAudioFileDispose(extFile);
        auto fb = DecodeWavFallback(filePath);
        if (fb.success) return fb;
        res.error = "Failed to configure 16kHz Float32 output format (code " + std::to_string(status) + ")";
        return res;
    }

    constexpr UInt32 kReadFrames = 16384;
    std::vector<float> chunk(kReadFrames);

    while (true) {
        AudioBufferList abl{};
        abl.mNumberBuffers = 1;
        abl.mBuffers[0].mNumberChannels = 1;
        abl.mBuffers[0].mDataByteSize = static_cast<UInt32>(chunk.size() * sizeof(float));
        abl.mBuffers[0].mData = chunk.data();

        UInt32 framesToRead = kReadFrames;
        status = ExtAudioFileRead(extFile, &framesToRead, &abl);
        if (status != noErr) {
            ExtAudioFileDispose(extFile);
            res.error = "ExtAudioFileRead failed (code " + std::to_string(status) + ")";
            return res;
        }
        if (framesToRead == 0) {
            break;
        }
        res.pcm16k.insert(res.pcm16k.end(), chunk.begin(), chunk.begin() + framesToRead);
    }

    ExtAudioFileDispose(extFile);
    res.sampleRate = 16000;
    res.durationMs = static_cast<int64_t>((res.pcm16k.size() * 1000ULL) / 16000ULL);
    res.success = !res.pcm16k.empty();
    if (!res.success) {
        res.error = "Decoded audio file contains no audio frames";
    }
    LOG_INFO("AudioFileDecoder", "Decoded audio file: " + filePath +
             " (" + std::to_string(res.durationMs) + " ms, " + std::to_string(res.pcm16k.size()) + " samples)");
    return res;
}

#elif defined(_WIN32)

DecodedAudio AudioFileDecoder::DecodeTo16kMono(const std::string& filePath) {
    DecodedAudio res;
    namespace fs = std::filesystem;
    std::error_code ec;
    if (filePath.empty() || !fs::is_regular_file(fs::u8path(filePath), ec)) {
        res.error = "Audio file not found: " + filePath;
        return res;
    }

    // WAV 优先走内置零依赖快速解码，其他格式走 Windows Media Foundation
    auto ext = fs::u8path(filePath).extension().u8string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == ".wav") {
        auto wav = DecodeWavFallback(filePath);
        if (wav.success) return wav;
    }

    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool coInit = SUCCEEDED(hrCo);
    HRESULT hrMf = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(hrMf)) {
        if (coInit) CoUninitialize();
        return DecodeWavFallback(filePath);
    }

    std::wstring wPath = wxString::FromUTF8(filePath).ToStdWstring();
    Microsoft::WRL::ComPtr<IMFSourceReader> reader;
    HRESULT hr = MFCreateSourceReaderFromURL(wPath.c_str(), nullptr, &reader);
    if (FAILED(hr) || !reader) {
        MFShutdown();
        if (coInit) CoUninitialize();
        res.error = "Media Foundation failed to open audio file";
        return res;
    }

    reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    reader->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);

    Microsoft::WRL::ComPtr<IMFMediaType> partialType;
    MFCreateMediaType(&partialType);
    partialType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    partialType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
    partialType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 1);
    partialType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 16000);
    partialType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 32);

    hr = reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, partialType.Get());
    if (FAILED(hr)) {
        MFShutdown();
        if (coInit) CoUninitialize();
        res.error = "Media Foundation failed to set 16kHz Float32 output type";
        return res;
    }

    while (true) {
        DWORD flags = 0;
        Microsoft::WRL::ComPtr<IMFSample> sample;
        hr = reader->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &flags, nullptr, &sample);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
            break;
        }
        if (!sample) continue;

        Microsoft::WRL::ComPtr<IMFMediaBuffer> buf;
        if (FAILED(sample->ConvertToContiguousBuffer(&buf)) || !buf) continue;

        BYTE* data = nullptr;
        DWORD curLen = 0;
        if (SUCCEEDED(buf->Lock(&data, nullptr, &curLen)) && data && curLen >= sizeof(float)) {
            size_t count = curLen / sizeof(float);
            const float* floats = reinterpret_cast<const float*>(data);
            res.pcm16k.insert(res.pcm16k.end(), floats, floats + count);
            buf->Unlock();
        }
    }

    MFShutdown();
    if (coInit) CoUninitialize();

    res.sampleRate = 16000;
    res.durationMs = static_cast<int64_t>((res.pcm16k.size() * 1000ULL) / 16000ULL);
    res.success = !res.pcm16k.empty();
    if (!res.success) {
        res.error = "Decoded audio file contains no audio frames";
    }
    return res;
}

#else

DecodedAudio AudioFileDecoder::DecodeTo16kMono(const std::string& filePath) {
    return DecodeWavFallback(filePath);
}

#endif

} // namespace LinguaAlpaca
