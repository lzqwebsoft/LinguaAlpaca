#pragma once
#pragma execution_character_set("utf-8")

#include <cstdint>
#include <string>
#include <vector>

namespace LinguaAlpaca {

struct DecodedAudio {
    std::vector<float> pcm16k; // 16kHz 单声道 Float32 PCM [-1.0, 1.0]
    int sampleRate{16000};
    int64_t durationMs{0};
    std::string error;
    bool success{false};
};

/**
 * @brief 原生跨平台音频文件解码器（零 FFmpeg 外部依赖）
 *
 * - macOS: 使用系统原生 AudioToolbox (ExtAudioFile)，支持 .wav/.mp3/.m4a/.aac/.flac/.caf/.aiff/.mp4/.mov
 * - Windows: 使用系统原生 Media Foundation (IMFSourceReader)，支持 .wav/.mp3/.m4a/.aac/.flac/.wma/.mp4
 * - 通用兜底: 内置纯 C++ WAV (PCM16 / Float32) 解码器
 */
class AudioFileDecoder {
public:
    /// 将任意受支持的音视频文件解码并重采样为 16kHz 单声道 Float32 PCM
    static DecodedAudio DecodeTo16kMono(const std::string& filePath);

    /// 纯 C++ WAV (16-bit PCM / 32-bit Float) 解码器（供跨平台兜底与单元测试）
    static DecodedAudio DecodeWavFallback(const std::string& filePath);
};

} // namespace LinguaAlpaca
