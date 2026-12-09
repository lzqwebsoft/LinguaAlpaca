#pragma execution_character_set("utf-8")
#include "AudioPlayerService.hpp"
#include "core/Logger.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>

#ifdef __APPLE__
#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <Foundation/Foundation.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>
#include <wx/string.h>
#endif

namespace LinguaAlpaca {

#ifdef __APPLE__

struct AudioPlayerService::Impl {
    AVPlayer* player{nil};
    AVPlayerItem* item{nil};
    int64_t durationMs{0};
    bool isPlaying{false};
};

AudioPlayerService::AudioPlayerService()
    : m_impl(std::make_unique<Impl>()) {
}

AudioPlayerService::~AudioPlayerService() {
    Unload();
}

bool AudioPlayerService::LoadFile(const std::string& filePath) {
    Unload();
    namespace fs = std::filesystem;
    std::error_code ec;
    if (filePath.empty() || !fs::is_regular_file(fs::u8path(filePath), ec)) {
        return false;
    }

    @autoreleasepool {
        NSString* nsPath = [NSString stringWithUTF8String:filePath.c_str()];
        if (!nsPath) return false;
        NSURL* url = [NSURL fileURLWithPath:nsPath];
        if (!url) return false;

        AVURLAsset* asset = [AVURLAsset URLAssetWithURL:url options:@{AVURLAssetPreferPreciseDurationAndTimingKey: @YES}];
        CMTime dur = [asset duration];
        double durSec = CMTIME_IS_NUMERIC(dur) ? CMTimeGetSeconds(dur) : 0.0;
        if (!std::isfinite(durSec) || durSec < 0.0) durSec = 0.0;

        AVPlayerItem* item = [AVPlayerItem playerItemWithAsset:asset];
        AVPlayer* player = [AVPlayer playerWithPlayerItem:item];
        if (!player) return false;

        m_impl->item = item;
        m_impl->player = player;
        m_impl->durationMs = static_cast<int64_t>(std::llround(durSec * 1000.0));
        m_impl->isPlaying = false;
        m_filePath = filePath;
        return true;
    }
}

void AudioPlayerService::Unload() {
    @autoreleasepool {
        if (m_impl && m_impl->player) {
            [m_impl->player pause];
            [m_impl->player replaceCurrentItemWithPlayerItem:nil];
            m_impl->player = nil;
            m_impl->item = nil;
        }
        if (m_impl) {
            m_impl->durationMs = 0;
            m_impl->isPlaying = false;
        }
    }
    m_filePath.clear();
}

bool AudioPlayerService::Play() {
    if (!m_impl || !m_impl->player) return false;
    @autoreleasepool {
        // 如果已播放到结尾，重播时自动回到起点
        int64_t cur = GetPositionMs();
        int64_t dur = GetDurationMs();
        if (dur > 0 && cur >= dur - 150) {
            [m_impl->player seekToTime:kCMTimeZero toleranceBefore:kCMTimeZero toleranceAfter:kCMTimeZero];
        }
        [m_impl->player play];
        m_impl->isPlaying = true;
    }
    return true;
}

void AudioPlayerService::Pause() {
    if (!m_impl || !m_impl->player) return;
    @autoreleasepool {
        [m_impl->player pause];
        m_impl->isPlaying = false;
    }
}

void AudioPlayerService::Stop() {
    if (!m_impl || !m_impl->player) return;
    @autoreleasepool {
        [m_impl->player pause];
        [m_impl->player seekToTime:kCMTimeZero toleranceBefore:kCMTimeZero toleranceAfter:kCMTimeZero];
        m_impl->isPlaying = false;
    }
}

void AudioPlayerService::SeekMs(int64_t positionMs) {
    if (!m_impl || !m_impl->player) return;
    int64_t dur = GetDurationMs();
    int64_t clamped = std::clamp<int64_t>(positionMs, 0, std::max<int64_t>(0, dur));
    @autoreleasepool {
        CMTime target = CMTimeMake(clamped, 1000);
        [m_impl->player seekToTime:target toleranceBefore:kCMTimeZero toleranceAfter:kCMTimeZero];
    }
}

bool AudioPlayerService::IsLoaded() const {
    return m_impl && m_impl->player != nil;
}

bool AudioPlayerService::IsPlaying() const {
    if (!m_impl || !m_impl->player) return false;
    @autoreleasepool {
        if (m_impl->player.rate <= 0.0f) {
            m_impl->isPlaying = false;
            return false;
        }
        int64_t dur = GetDurationMs();
        int64_t cur = GetPositionMs();
        if (dur > 0 && cur >= dur - 50) {
            [m_impl->player pause];
            m_impl->isPlaying = false;
            return false;
        }
        return m_impl->isPlaying;
    }
}

int64_t AudioPlayerService::GetPositionMs() const {
    if (!m_impl || !m_impl->player) return 0;
    @autoreleasepool {
        CMTime t = [m_impl->player currentTime];
        double sec = CMTIME_IS_NUMERIC(t) ? CMTimeGetSeconds(t) : 0.0;
        if (!std::isfinite(sec) || sec < 0.0) return 0;
        return static_cast<int64_t>(std::llround(sec * 1000.0));
    }
}

int64_t AudioPlayerService::GetDurationMs() const {
    if (!m_impl) return 0;
    if (m_impl->durationMs > 0) return m_impl->durationMs;
    if (m_impl->item) {
        @autoreleasepool {
            CMTime dur = [m_impl->item duration];
            if (CMTIME_IS_NUMERIC(dur)) {
                double sec = CMTimeGetSeconds(dur);
                if (std::isfinite(sec) && sec > 0.0) {
                    m_impl->durationMs = static_cast<int64_t>(std::llround(sec * 1000.0));
                }
            }
        }
    }
    return m_impl->durationMs;
}

#elif defined(_WIN32)

struct AudioPlayerService::Impl {
    std::wstring alias{L"LinguaAlpacaPreviewAudio"};
    bool loaded{false};
    bool isPlaying{false};
    int64_t durationMs{0};
};

AudioPlayerService::AudioPlayerService()
    : m_impl(std::make_unique<Impl>()) {
}

AudioPlayerService::~AudioPlayerService() {
    Unload();
}

bool AudioPlayerService::LoadFile(const std::string& filePath) {
    Unload();
    namespace fs = std::filesystem;
    std::error_code ec;
    if (filePath.empty() || !fs::is_regular_file(fs::u8path(filePath), ec)) {
        return false;
    }

    std::wstring wPath = wxString::FromUTF8(filePath).ToStdWstring();
    std::wstring openCmd = L"open \"" + wPath + L"\" alias " + m_impl->alias;
    if (mciSendStringW(openCmd.c_str(), nullptr, 0, nullptr) != 0) {
        return false;
    }

    std::wstring fmtCmd = L"set " + m_impl->alias + L" time format milliseconds";
    mciSendStringW(fmtCmd.c_str(), nullptr, 0, nullptr);

    wchar_t lenBuf[64] = {0};
    std::wstring lenCmd = L"status " + m_impl->alias + L" length";
    if (mciSendStringW(lenCmd.c_str(), lenBuf, 63, nullptr) == 0) {
        m_impl->durationMs = _wtoll(lenBuf);
    }

    m_impl->loaded = true;
    m_impl->isPlaying = false;
    m_filePath = filePath;
    return true;
}

void AudioPlayerService::Unload() {
    if (m_impl && m_impl->loaded) {
        std::wstring closeCmd = L"close " + m_impl->alias;
        mciSendStringW(closeCmd.c_str(), nullptr, 0, nullptr);
        m_impl->loaded = false;
        m_impl->isPlaying = false;
        m_impl->durationMs = 0;
    }
    m_filePath.clear();
}

bool AudioPlayerService::Play() {
    if (!m_impl || !m_impl->loaded) return false;
    int64_t cur = GetPositionMs();
    if (m_impl->durationMs > 0 && cur >= m_impl->durationMs - 150) {
        SeekMs(0);
    }
    std::wstring cmd = L"play " + m_impl->alias;
    if (mciSendStringW(cmd.c_str(), nullptr, 0, nullptr) == 0) {
        m_impl->isPlaying = true;
        return true;
    }
    return false;
}

void AudioPlayerService::Pause() {
    if (!m_impl || !m_impl->loaded) return;
    std::wstring cmd = L"pause " + m_impl->alias;
    mciSendStringW(cmd.c_str(), nullptr, 0, nullptr);
    m_impl->isPlaying = false;
}

void AudioPlayerService::Stop() {
    if (!m_impl || !m_impl->loaded) return;
    Pause();
    SeekMs(0);
}

void AudioPlayerService::SeekMs(int64_t positionMs) {
    if (!m_impl || !m_impl->loaded) return;
    int64_t clamped = std::clamp<int64_t>(positionMs, 0, std::max<int64_t>(0, m_impl->durationMs));
    bool wasPlaying = IsPlaying();
    std::wstring cmd = L"seek " + m_impl->alias + L" to " + std::to_wstring(clamped);
    mciSendStringW(cmd.c_str(), nullptr, 0, nullptr);
    if (wasPlaying) {
        Play();
    }
}

bool AudioPlayerService::IsLoaded() const {
    return m_impl && m_impl->loaded;
}

bool AudioPlayerService::IsPlaying() const {
    if (!m_impl || !m_impl->loaded) return false;
    wchar_t modeBuf[64] = {0};
    std::wstring cmd = L"status " + m_impl->alias + L" mode";
    if (mciSendStringW(cmd.c_str(), modeBuf, 63, nullptr) == 0) {
        bool playing = (wcscmp(modeBuf, L"playing") == 0);
        m_impl->isPlaying = playing;
        return playing;
    }
    return false;
}

int64_t AudioPlayerService::GetPositionMs() const {
    if (!m_impl || !m_impl->loaded) return 0;
    wchar_t posBuf[64] = {0};
    std::wstring cmd = L"status " + m_impl->alias + L" position";
    if (mciSendStringW(cmd.c_str(), posBuf, 63, nullptr) == 0) {
        return _wtoll(posBuf);
    }
    return 0;
}

int64_t AudioPlayerService::GetDurationMs() const {
    return m_impl ? m_impl->durationMs : 0;
}

#else

struct AudioPlayerService::Impl {};
AudioPlayerService::AudioPlayerService() : m_impl(std::make_unique<Impl>()) {}
AudioPlayerService::~AudioPlayerService() = default;
bool AudioPlayerService::LoadFile(const std::string&) { return false; }
void AudioPlayerService::Unload() { m_filePath.clear(); }
bool AudioPlayerService::Play() { return false; }
void AudioPlayerService::Pause() {}
void AudioPlayerService::Stop() {}
void AudioPlayerService::SeekMs(int64_t) {}
bool AudioPlayerService::IsLoaded() const { return false; }
bool AudioPlayerService::IsPlaying() const { return false; }
int64_t AudioPlayerService::GetPositionMs() const { return 0; }
int64_t AudioPlayerService::GetDurationMs() const { return 0; }

#endif

} // namespace LinguaAlpaca
