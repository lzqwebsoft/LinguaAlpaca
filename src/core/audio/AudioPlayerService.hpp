#pragma once
#pragma execution_character_set("utf-8")

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace LinguaAlpaca {

/**
 * @brief 轻量级原生跨平台音频试听播放器（零第三方依赖）
 *
 * - macOS: 基于 AVFoundation (AVPlayer)，支持 .wav/.mp3/.m4a/.aac/.flac/.caf/.mp4/.mov 等音视频文件
 * - Windows: 基于 WinMM MCI (mciSendStringW)
 * - 支持毫秒级 Seek、总时长预加载、播放/暂停/停止控制
 */
class AudioPlayerService {
public:
    AudioPlayerService();
    ~AudioPlayerService();

    AudioPlayerService(const AudioPlayerService&) = delete;
    AudioPlayerService& operator=(const AudioPlayerService&) = delete;

    /// 加载音频文件并解析总时长（不自动开始播放）
    bool LoadFile(const std::string& filePath);
    void Unload();

    bool Play();
    void Pause();
    void Stop();
    void SeekMs(int64_t positionMs);

    bool IsLoaded() const;
    bool IsPlaying() const;
    int64_t GetPositionMs() const;
    int64_t GetDurationMs() const;
    const std::string& GetFilePath() const { return m_filePath; }

private:
    std::string m_filePath;
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace LinguaAlpaca
