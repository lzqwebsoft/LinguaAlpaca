#pragma execution_character_set("utf-8")
#include "AudioCaptureService.hpp"
#include "core/Logger.hpp"
#include "engine/SenseVoiceAsrEngine.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#import <AVFoundation/AVFoundation.h>
#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreMedia/CoreMedia.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

@interface LAScreenAudioOutput : NSObject <SCStreamOutput, SCStreamDelegate>
@property(nonatomic, assign) std::function<void(const float*, size_t)>* pcmCallback;
@property(nonatomic, assign) std::function<void(const std::string&)>* errorCallback;
@end

@implementation LAScreenAudioOutput

- (void)stream:(SCStream*)stream didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer ofType:(SCStreamOutputType)type {
    (void)stream;
    if (type != SCStreamOutputTypeAudio || !sampleBuffer || !self.pcmCallback || !(*self.pcmCallback)) {
        return;
    }
    if (!CMSampleBufferDataIsReady(sampleBuffer)) {
        return;
    }

    CMFormatDescriptionRef fmtDesc = CMSampleBufferGetFormatDescription(sampleBuffer);
    const AudioStreamBasicDescription* asbd = fmtDesc ? CMAudioFormatDescriptionGetStreamBasicDescription(fmtDesc) : nullptr;
    if (!asbd || asbd->mChannelsPerFrame == 0) {
        return;
    }

    size_t bufferListSizeNeeded = 0;
    OSStatus status = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
        sampleBuffer, &bufferListSizeNeeded, nullptr, 0, nullptr, nullptr, 0, nullptr);
    if (status != noErr || bufferListSizeNeeded == 0) {
        return;
    }

    std::vector<uint8_t> listMem(bufferListSizeNeeded);
    AudioBufferList* abl = reinterpret_cast<AudioBufferList*>(listMem.data());
    CMBlockBufferRef blockBuffer = nullptr;
    status = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
        sampleBuffer, nullptr, abl, bufferListSizeNeeded, nullptr, nullptr,
        kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment, &blockBuffer);
    if (status != noErr || !blockBuffer) {
        if (blockBuffer) CFRelease(blockBuffer);
        return;
    }

    const uint32_t channels = asbd->mChannelsPerFrame;
    const bool isFloat = (asbd->mFormatFlags & kAudioFormatFlagIsFloat) != 0;
    const bool isNonInterleaved = (asbd->mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0;
    const int srcRate = static_cast<int>(std::lround(asbd->mSampleRate));

    std::vector<float> mono;
    if (isFloat && asbd->mBitsPerChannel == 32) {
        if (isNonInterleaved && abl->mNumberBuffers >= 1) {
            size_t frames = abl->mBuffers[0].mDataByteSize / sizeof(float);
            mono.assign(frames, 0.0f);
            uint32_t validBufs = (std::min)(static_cast<uint32_t>(abl->mNumberBuffers), channels);
            for (uint32_t c = 0; c < validBufs; ++c) {
                const float* src = static_cast<const float*>(abl->mBuffers[c].mData);
                if (!src) continue;
                size_t n = (std::min)(frames, static_cast<size_t>(abl->mBuffers[c].mDataByteSize / sizeof(float)));
                for (size_t i = 0; i < n; ++i) {
                    mono[i] += src[i];
                }
            }
            if (validBufs > 1) {
                float inv = 1.0f / static_cast<float>(validBufs);
                for (float& v : mono) v *= inv;
            }
        } else if (abl->mNumberBuffers >= 1 && abl->mBuffers[0].mData) {
            const float* src = static_cast<const float*>(abl->mBuffers[0].mData);
            size_t totalFloats = abl->mBuffers[0].mDataByteSize / sizeof(float);
            size_t frames = totalFloats / channels;
            mono.resize(frames, 0.0f);
            float inv = 1.0f / static_cast<float>(channels);
            for (size_t i = 0; i < frames; ++i) {
                float sum = 0.0f;
                for (uint32_t c = 0; c < channels; ++c) {
                    sum += src[i * channels + c];
                }
                mono[i] = sum * inv;
            }
        }
    } else if (!isFloat && asbd->mBitsPerChannel == 16 && abl->mNumberBuffers >= 1 && abl->mBuffers[0].mData) {
        const int16_t* src = static_cast<const int16_t*>(abl->mBuffers[0].mData);
        size_t totalSamples = abl->mBuffers[0].mDataByteSize / sizeof(int16_t);
        size_t frames = totalSamples / channels;
        mono.resize(frames, 0.0f);
        float inv = 1.0f / (32768.0f * static_cast<float>(channels));
        for (size_t i = 0; i < frames; ++i) {
            float sum = 0.0f;
            for (uint32_t c = 0; c < channels; ++c) {
                sum += static_cast<float>(src[i * channels + c]);
            }
            mono[i] = sum * inv;
        }
    }

    CFRelease(blockBuffer);

    if (!mono.empty()) {
        if (srcRate > 0 && srcRate != 16000) {
            auto resampled = LinguaAlpaca::SenseVoiceAsrEngine::ResampleTo16k(mono.data(), mono.size(), srcRate);
            if (!resampled.empty()) {
                (*self.pcmCallback)(resampled.data(), resampled.size());
            }
        } else {
            (*self.pcmCallback)(mono.data(), mono.size());
        }
    }
}

- (void)stream:(SCStream*)stream didStopWithError:(NSError*)error {
    (void)stream;
    if (error && self.errorCallback && *self.errorCallback) {
        std::string msg = error.localizedDescription ? [error.localizedDescription UTF8String] : "ScreenCaptureKit stream stopped";
        (*self.errorCallback)(msg);
    }
}

@end

#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#endif

namespace LinguaAlpaca {

struct AudioCaptureService::Impl {
    AudioPcmCallback pcmCallback;
    AudioErrorCallback errorCallback;
    std::mutex stateMutex;

#if defined(__APPLE__)
    SCStream* scStream{nil};
    LAScreenAudioOutput* scOutput{nil};
    dispatch_queue_t audioQueue{nil};
    AVAudioEngine* micEngine{nil};
#elif defined(_WIN32)
    std::thread captureThread;
    std::atomic<bool> stopFlag{false};
#endif
};

AudioCaptureService::AudioCaptureService()
    : m_impl(std::make_unique<Impl>()) {
}

AudioCaptureService::~AudioCaptureService() {
    Stop();
}

bool AudioCaptureService::HasSystemAudioPermission() {
#if defined(__APPLE__)
    return CGPreflightScreenCaptureAccess();
#else
    return true;
#endif
}

void AudioCaptureService::RequestOrOpenSystemAudioPermission() {
#if defined(__APPLE__)
    CGRequestScreenCaptureAccess();
    NSURL* url = [NSURL URLWithString:@"x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture"];
    if (url) {
        [[NSWorkspace sharedWorkspace] openURL:url];
    }
#endif
}

bool AudioCaptureService::Start(AudioCaptureSource source,
                                AudioPcmCallback onPcm,
                                AudioErrorCallback onError) {
    Stop();

    std::lock_guard<std::mutex> lock(m_impl->stateMutex);
    m_source = source;
    m_impl->pcmCallback = std::move(onPcm);
    m_impl->errorCallback = std::move(onError);

#if defined(__APPLE__)
    if (source == AudioCaptureSource::SystemOutput) {
        if (@available(macOS 13.0, *)) {
            dispatch_semaphore_t sem = dispatch_semaphore_create(0);
            __block SCShareableContent* capturedContent = nil;
            __block NSError* contentError = nil;

            [SCShareableContent getShareableContentExcludingDesktopWindows:NO
                                                       onScreenWindowsOnly:NO
                                                         completionHandler:^(SCShareableContent* content, NSError* error) {
                                                             capturedContent = content;
                                                             contentError = error;
                                                             dispatch_semaphore_signal(sem);
                                                         }];

            dispatch_time_t timeout = dispatch_time(DISPATCH_TIME_NOW, 5LL * NSEC_PER_SEC);
            if (dispatch_semaphore_wait(sem, timeout) != 0) {
                std::string err = "Timed out waiting for ScreenCaptureKit content enumeration.";
                LOG_ERROR("AudioCapture", err);
                if (m_impl->errorCallback) m_impl->errorCallback(err);
                return false;
            }

            if (contentError || !capturedContent || capturedContent.displays.count == 0) {
                std::string err = contentError && contentError.localizedDescription
                                      ? [contentError.localizedDescription UTF8String]
                                      : "Screen & System Audio Recording permission is required on macOS.";
                LOG_ERROR("AudioCapture", "ScreenCaptureKit unavailable: " + err);
                if (m_impl->errorCallback) m_impl->errorCallback(err);
                return false;
            }

            SCDisplay* primaryDisplay = capturedContent.displays.firstObject;
            SCContentFilter* filter = [[SCContentFilter alloc] initWithDisplay:primaryDisplay excludingWindows:@[]];

            SCStreamConfiguration* config = [[SCStreamConfiguration alloc] init];
            config.capturesAudio = YES;
            config.excludesCurrentProcessAudio = YES;
            config.sampleRate = 16000;
            config.channelCount = 1;
            // 最小化视频帧开销（ScreenCaptureKit 仅需极小占位尺寸即可回调音频流）
            config.width = 2;
            config.height = 2;
            config.minimumFrameInterval = CMTimeMake(1, 1);

            m_impl->scOutput = [[LAScreenAudioOutput alloc] init];
            m_impl->scOutput.pcmCallback = &m_impl->pcmCallback;
            m_impl->scOutput.errorCallback = &m_impl->errorCallback;
            m_impl->audioQueue = dispatch_queue_create("com.linguaalpaca.audio.capture", DISPATCH_QUEUE_SERIAL);

            m_impl->scStream = [[SCStream alloc] initWithFilter:filter configuration:config delegate:m_impl->scOutput];
            NSError* addErr = nil;
            BOOL added = [m_impl->scStream addStreamOutput:m_impl->scOutput
                                                      type:SCStreamOutputTypeAudio
                                        sampleHandlerQueue:m_impl->audioQueue
                                                     error:&addErr];
            if (!added || addErr) {
                std::string err = addErr && addErr.localizedDescription ? [addErr.localizedDescription UTF8String] : "Failed to attach audio stream output";
                LOG_ERROR("AudioCapture", err);
                m_impl->scStream = nil;
                m_impl->scOutput = nil;
                if (m_impl->errorCallback) m_impl->errorCallback(err);
                return false;
            }

            dispatch_semaphore_t startSem = dispatch_semaphore_create(0);
            __block NSError* startErr = nil;
            [m_impl->scStream startCaptureWithCompletionHandler:^(NSError* error) {
                startErr = error;
                dispatch_semaphore_signal(startSem);
            }];

            if (dispatch_semaphore_wait(startSem, timeout) != 0 || startErr) {
                std::string err = startErr && startErr.localizedDescription ? [startErr.localizedDescription UTF8String] : "Failed to start ScreenCaptureKit audio capture";
                LOG_ERROR("AudioCapture", err);
                m_impl->scStream = nil;
                m_impl->scOutput = nil;
                if (m_impl->errorCallback) m_impl->errorCallback(err);
                return false;
            }

            m_running.store(true, std::memory_order_release);
            LOG_INFO("AudioCapture", "Started macOS ScreenCaptureKit system audio capture (16kHz mono).");
            return true;
        } else {
            std::string err = "System audio loopback capture requires macOS 13.0 or later.";
            LOG_ERROR("AudioCapture", err);
            if (m_impl->errorCallback) m_impl->errorCallback(err);
            return false;
        }
    } else {
        // Microphone capture via AVAudioEngine
        m_impl->micEngine = [[AVAudioEngine alloc] init];
        AVAudioInputNode* inputNode = m_impl->micEngine.inputNode;
        AVAudioFormat* hwFormat = [inputNode outputFormatForBus:0];
        if (!hwFormat || hwFormat.channelCount == 0 || hwFormat.sampleRate <= 0) {
            std::string err = "No active microphone input device available.";
            LOG_ERROR("AudioCapture", err);
            m_impl->micEngine = nil;
            if (m_impl->errorCallback) m_impl->errorCallback(err);
            return false;
        }

        const int srcRate = static_cast<int>(std::lround(hwFormat.sampleRate));
        auto* cbPtr = &m_impl->pcmCallback;

        [inputNode installTapOnBus:0
                        bufferSize:1024
                            format:hwFormat
                             block:^(AVAudioPCMBuffer* buffer, AVAudioTime* when) {
                                 (void)when;
                                 if (!buffer || buffer.frameLength == 0 || !cbPtr || !(*cbPtr)) return;
                                 AVAudioFrameCount frames = buffer.frameLength;
                                 AVAudioChannelCount ch = buffer.format.channelCount;
                                 if (!buffer.floatChannelData || ch == 0) return;
                                 std::vector<float> mono(frames, 0.0f);
                                 float inv = 1.0f / static_cast<float>(ch);
                                 for (AVAudioChannelCount c = 0; c < ch; ++c) {
                                     const float* src = buffer.floatChannelData[c];
                                     for (AVAudioFrameCount i = 0; i < frames; ++i) {
                                         mono[i] += src[i] * inv;
                                     }
                                 }
                                 if (srcRate != 16000) {
                                     auto resampled = SenseVoiceAsrEngine::ResampleTo16k(mono.data(), mono.size(), srcRate);
                                     if (!resampled.empty()) (*cbPtr)(resampled.data(), resampled.size());
                                 } else {
                                     (*cbPtr)(mono.data(), mono.size());
                                 }
                             }];

        NSError* micErr = nil;
        if (![m_impl->micEngine startAndReturnError:&micErr]) {
            std::string err = micErr && micErr.localizedDescription ? [micErr.localizedDescription UTF8String] : "Failed to start AVAudioEngine microphone capture";
            LOG_ERROR("AudioCapture", err);
            [inputNode removeTapOnBus:0];
            m_impl->micEngine = nil;
            if (m_impl->errorCallback) m_impl->errorCallback(err);
            return false;
        }

        m_running.store(true, std::memory_order_release);
        LOG_INFO("AudioCapture", "Started macOS AVAudioEngine microphone capture.");
        return true;
    }

#elif defined(_WIN32)
    m_impl->stopFlag.store(false, std::memory_order_release);
    m_running.store(true, std::memory_order_release);

    m_impl->captureThread = std::thread([this, source]() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bool comInit = SUCCEEDED(hr);

        IMMDeviceEnumerator* enumerator = nullptr;
        IMMDevice* device = nullptr;
        IAudioClient* audioClient = nullptr;
        IAudioCaptureClient* captureClient = nullptr;
        WAVEFORMATEX* mixFormat = nullptr;

        auto fail = [&](const std::string& msg) {
            LOG_ERROR("AudioCapture", msg);
            if (m_impl->errorCallback) m_impl->errorCallback(msg);
            m_running.store(false, std::memory_order_release);
        };

        hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                              __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
        if (FAILED(hr) || !enumerator) {
            fail("Failed to create WASAPI MMDeviceEnumerator.");
            goto cleanup;
        }

        hr = enumerator->GetDefaultAudioEndpoint(
            source == AudioCaptureSource::SystemOutput ? eRender : eCapture,
            eConsole, &device);
        if (FAILED(hr) || !device) {
            fail("Failed to get default WASAPI audio endpoint.");
            goto cleanup;
        }

        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&audioClient));
        if (FAILED(hr) || !audioClient) {
            fail("Failed to activate WASAPI IAudioClient.");
            goto cleanup;
        }

        hr = audioClient->GetMixFormat(&mixFormat);
        if (FAILED(hr) || !mixFormat) {
            fail("Failed to query WASAPI mix format.");
            goto cleanup;
        }

        {
            DWORD flags = (source == AudioCaptureSource::SystemOutput) ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0;
            REFERENCE_TIME hnsRequestedDuration = 1000000; // 100ms
            hr = audioClient->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, hnsRequestedDuration, 0, mixFormat, nullptr);
            if (FAILED(hr)) {
                fail("Failed to initialize WASAPI audio client.");
                goto cleanup;
            }
        }

        hr = audioClient->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&captureClient));
        if (FAILED(hr) || !captureClient) {
            fail("Failed to acquire IAudioCaptureClient.");
            goto cleanup;
        }

        hr = audioClient->Start();
        if (FAILED(hr)) {
            fail("Failed to start WASAPI audio stream.");
            goto cleanup;
        }

        LOG_INFO("AudioCapture", "Started Windows WASAPI audio capture.");
        {
            const int srcRate = static_cast<int>(mixFormat->nSamplesPerSec);
            const int channels = static_cast<int>(mixFormat->nChannels);
            const bool isFloat = (mixFormat->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) ||
                                 (mixFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mixFormat->wBitsPerSample == 32);

            while (!m_impl->stopFlag.load(std::memory_order_acquire)) {
                UINT32 packetLength = 0;
                hr = captureClient->GetNextPacketSize(&packetLength);
                if (FAILED(hr)) break;

                if (packetLength == 0) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    continue;
                }

                while (packetLength > 0 && !m_impl->stopFlag.load(std::memory_order_acquire)) {
                    BYTE* data = nullptr;
                    UINT32 numFrames = 0;
                    DWORD flags = 0;
                    hr = captureClient->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr);
                    if (FAILED(hr)) break;

                    std::vector<float> mono(numFrames, 0.0f);
                    if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT) && data && channels > 0) {
                        float inv = 1.0f / static_cast<float>(channels);
                        if (isFloat) {
                            const float* fdata = reinterpret_cast<const float*>(data);
                            for (UINT32 i = 0; i < numFrames; ++i) {
                                float sum = 0.0f;
                                for (int c = 0; c < channels; ++c) sum += fdata[i * channels + c];
                                mono[i] = sum * inv;
                            }
                        } else if (mixFormat->wBitsPerSample == 16) {
                            const int16_t* sdata = reinterpret_cast<const int16_t*>(data);
                            float scale = inv / 32768.0f;
                            for (UINT32 i = 0; i < numFrames; ++i) {
                                float sum = 0.0f;
                                for (int c = 0; c < channels; ++c) sum += static_cast<float>(sdata[i * channels + c]);
                                mono[i] = sum * scale;
                            }
                        }
                    }

                    captureClient->ReleaseBuffer(numFrames);

                    if (!mono.empty() && m_impl->pcmCallback) {
                        if (srcRate != 16000) {
                            auto resampled = SenseVoiceAsrEngine::ResampleTo16k(mono.data(), mono.size(), srcRate);
                            if (!resampled.empty()) m_impl->pcmCallback(resampled.data(), resampled.size());
                        } else {
                            m_impl->pcmCallback(mono.data(), mono.size());
                        }
                    }

                    hr = captureClient->GetNextPacketSize(&packetLength);
                    if (FAILED(hr)) break;
                }
            }
            audioClient->Stop();
        }

    cleanup:
        if (mixFormat) CoTaskMemFree(mixFormat);
        if (captureClient) captureClient->Release();
        if (audioClient) audioClient->Release();
        if (device) device->Release();
        if (enumerator) enumerator->Release();
        if (comInit) CoUninitialize();
    });
    return true;
#else
    if (m_impl->errorCallback) {
        m_impl->errorCallback("System audio capture is not supported on this platform.");
    }
    return false;
#endif
}

void AudioCaptureService::Stop() {
    m_running.store(false, std::memory_order_release);

#if defined(__APPLE__)
    std::lock_guard<std::mutex> lock(m_impl->stateMutex);
    if (m_impl->scStream) {
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        [m_impl->scStream stopCaptureWithCompletionHandler:^(NSError* error) {
            (void)error;
            dispatch_semaphore_signal(sem);
        }];
        dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 2LL * NSEC_PER_SEC));
        m_impl->scStream = nil;
    }
    if (m_impl->scOutput) {
        m_impl->scOutput.pcmCallback = nullptr;
        m_impl->scOutput.errorCallback = nullptr;
        m_impl->scOutput = nil;
    }
    m_impl->audioQueue = nil;
    if (m_impl->micEngine) {
        [m_impl->micEngine.inputNode removeTapOnBus:0];
        [m_impl->micEngine stop];
        m_impl->micEngine = nil;
    }
#elif defined(_WIN32)
    m_impl->stopFlag.store(true, std::memory_order_release);
    if (m_impl->captureThread.joinable()) {
        m_impl->captureThread.join();
    }
#endif
}

} // namespace LinguaAlpaca
