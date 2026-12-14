#pragma execution_character_set("utf-8")
#include <catch2/catch.hpp>

#include "core/Config.hpp"
#include "core/ModelManager.hpp"
#include "core/audio/AudioFileDecoder.hpp"
#include "core/audio/AudioPlayerService.hpp"
#include "core/subtitle/LiveSubtitleService.hpp"
#include "engine/SenseVoiceAsrEngine.hpp"
#include "engine/CohereAsrEngine.hpp"
#include "engine/SileroVadEngine.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <vector>

using namespace LinguaAlpaca;

namespace {

constexpr double kTestPi = 3.14159265358979323846;

std::vector<float> MakeSineWave(int sampleRate, double freqHz, double durationSec, float amplitude) {
    size_t n = static_cast<size_t>(sampleRate * durationSec);
    std::vector<float> out(n);
    for (size_t i = 0; i < n; ++i) {
        out[i] = amplitude * static_cast<float>(std::sin(2.0 * kTestPi * freqHz * i / sampleRate));
    }
    return out;
}

} // namespace

TEST_CASE("SenseVoiceAsrEngine DSP, CMVN, Vocab, and CTC decoding", "[Asr]") {
    SECTION("ResampleTo16k converts 48kHz to 16kHz accurately") {
        auto wave48k = MakeSineWave(48000, 440.0, 0.5, 0.8f);
        auto wave16k = SenseVoiceAsrEngine::ResampleTo16k(wave48k.data(), wave48k.size(), 48000);
        REQUIRE(wave16k.size() == 8000);

        float maxAmp = 0.0f;
        for (float v : wave16k) {
            maxAmp = std::max(maxAmp, std::abs(v));
        }
        REQUIRE(maxAmp == Approx(0.8f).margin(0.05f));

        // 16kHz passthrough
        auto pass = SenseVoiceAsrEngine::ResampleTo16k(wave16k.data(), wave16k.size(), 16000);
        REQUIRE(pass.size() == wave16k.size());
    }

    SECTION("ComputeLfrFeatures produces valid 560-dim finite frames with CMVN") {
        auto pcm = MakeSineWave(16000, 500.0, 1.0, 0.25f);
        std::vector<float> addShift(560, -1.0f);
        std::vector<float> rescale(560, 0.5f);

        std::vector<float> feats;
        int numFrames = 0;
        REQUIRE(SenseVoiceAsrEngine::ComputeLfrFeatures(pcm.data(), pcm.size(), addShift, rescale, feats, numFrames));

        // 16000 samples -> floor((16000 - 400)/160) + 1 = 98 fbank frames -> ceil(98 / 6) = 17 LFR frames
        REQUIRE(numFrames == 17);
        REQUIRE(feats.size() == static_cast<size_t>(numFrames) * 560);
        for (float v : feats) {
            REQUIRE(std::isfinite(v));
        }
    }

    SECTION("ParseAmMvn parses Kaldi AddShift and Rescale 560-dim vectors") {
        auto tmpDir = std::filesystem::temp_directory_path() / "lingua_alpaca_asr_test_mvn";
        std::filesystem::create_directories(tmpDir);
        auto mvnPath = tmpDir / "am.mvn";

        {
            std::ofstream ofs(mvnPath);
            ofs << "<Nnet>\n";
            ofs << "<Splice> 560 80\n";
            ofs << "<AddShift> 560 560\n";
            ofs << "<LearnRateCoef> 0 [ ";
            for (int i = 0; i < 560; ++i) ofs << (i == 0 ? -5.25f : -1.0f) << " ";
            ofs << "]\n";
            ofs << "<Rescale> 560 560\n";
            ofs << "<LearnRateCoef> 0 [ ";
            for (int i = 0; i < 560; ++i) ofs << (i == 0 ? 0.25f : 0.5f) << " ";
            ofs << "]\n";
            ofs << "</Nnet>\n";
        }

        std::vector<float> shift, scale;
        REQUIRE(SenseVoiceAsrEngine::ParseAmMvn(mvnPath.string(), shift, scale));
        REQUIRE(shift.size() == 560);
        REQUIRE(scale.size() == 560);
        REQUIRE(shift[0] == Approx(-5.25f));
        REQUIRE(shift[559] == Approx(-1.0f));
        REQUIRE(scale[0] == Approx(0.25f));
        REQUIRE(scale[559] == Approx(0.5f));

        std::filesystem::remove_all(tmpDir);
    }

    SECTION("LoadVocab supports both tokens.json and tokens.txt") {
        auto tmpDir = std::filesystem::temp_directory_path() / "lingua_alpaca_asr_test_vocab";
        std::filesystem::remove_all(tmpDir);
        std::filesystem::create_directories(tmpDir);

        {
            std::ofstream ofs(tmpDir / "tokens.json");
            ofs << R"(["<blank>", "<|zh|>", "<|en|>", "▁Hello", "▁world", "你好"])";
        }
        std::vector<std::string> vocab;
        REQUIRE(SenseVoiceAsrEngine::LoadVocab(tmpDir.string(), vocab));
        REQUIRE(vocab.size() == 6);
        REQUIRE(vocab[3] == "▁Hello");
        REQUIRE(vocab[5] == "你好");

        // Remove tokens.json and test tokens.txt fallback
        std::filesystem::remove(tmpDir / "tokens.json");
        {
            std::ofstream ofs(tmpDir / "tokens.txt");
            ofs << "<blank> 0\n<|en|> 1\n▁Test 2\n";
        }
        vocab.clear();
        REQUIRE(SenseVoiceAsrEngine::LoadVocab(tmpDir.string(), vocab));
        REQUIRE(vocab.size() == 3);
        REQUIRE(vocab[2] == "▁Test");

        std::filesystem::remove_all(tmpDir);
    }

    SECTION("DecodeCtcTokens collapses repeats, skips blanks, extracts language and formats text") {
        std::vector<std::string> vocab = {
            "<blank>",   // 0
            "<|en|>",    // 1
            "<|NEUTRAL|>", // 2
            "<|Speech|>",  // 3
            "<|withitn|>", // 4
            "▁Hello",    // 5
            "▁world",    // 6
            "!",         // 7
            "<|zh|>",    // 8
            "▁你好",     // 9
            "▁世界",     // 10
            "<|nospeech|>" // 11
        };

        std::string lang;
        // English CTC sequence with repeats & blanks
        std::vector<int> enIds = { 1, 2, 3, 4, 0, 5, 5, 0, 6, 0, 7, 7 };
        std::string enText = SenseVoiceAsrEngine::DecodeCtcTokens(enIds, vocab, lang);
        REQUIRE(lang == "en");
        REQUIRE(enText == "Hello world!");

        // Chinese CTC sequence should collapse extra spaces between CJK characters
        std::vector<int> zhIds = { 8, 2, 3, 4, 9, 0, 10 };
        std::string zhText = SenseVoiceAsrEngine::DecodeCtcTokens(zhIds, vocab, lang);
        REQUIRE(lang == "zh");
        REQUIRE(zhText == "你好世界");

        // nospeech returns empty text
        std::vector<int> noSpeechIds = { 11, 0, 0 };
        std::string emptyText = SenseVoiceAsrEngine::DecodeCtcTokens(noSpeechIds, vocab, lang);
        REQUIRE(lang == "nospeech");
        REQUIRE(emptyText.empty());
    }

    SECTION("MapLanguageToId maps SenseVoice language conditions") {
        REQUIRE(SenseVoiceAsrEngine::MapLanguageToId("auto") == 0);
        REQUIRE(SenseVoiceAsrEngine::MapLanguageToId("zh") == 3);
        REQUIRE(SenseVoiceAsrEngine::MapLanguageToId("en") == 4);
        REQUIRE(SenseVoiceAsrEngine::MapLanguageToId("yue") == 7);
        REQUIRE(SenseVoiceAsrEngine::MapLanguageToId("ja") == 11);
        REQUIRE(SenseVoiceAsrEngine::MapLanguageToId("ko") == 12);
    }
}

TEST_CASE("SileroVadEngine energy fallback and path resolution", "[Asr][Vad]") {
    SileroVadEngine vad;
    REQUIRE_FALSE(vad.IsLoaded());

    SECTION("Silence vs Speech energy separation") {
        std::vector<float> silence(512, 0.0f);
        auto speech = MakeSineWave(16000, 300.0, 0.032, 0.12f);

        float silenceRms = SileroVadEngine::ComputeRms(silence.data(), silence.size());
        float speechRms = SileroVadEngine::ComputeRms(speech.data(), speech.size());
        REQUIRE(silenceRms < 0.001f);
        REQUIRE(speechRms > 0.05f);

        float silenceProb = vad.ProcessChunk(silence.data(), silence.size(), 16000);
        float speechProb = vad.ProcessChunk(speech.data(), speech.size(), 16000);
        REQUIRE(silenceProb < 0.1f);
        REQUIRE(speechProb > 0.7f);
    }

    SECTION("ResolveVadModelPath locates onnx subdirectory automatically") {
        auto tmpDir = std::filesystem::temp_directory_path() / "lingua_alpaca_vad_resolve_test";
        std::filesystem::remove_all(tmpDir);
        std::filesystem::create_directories(tmpDir / "onnx");
        {
            std::ofstream ofs(tmpDir / "onnx" / "model.onnx");
            ofs << "placeholder";
        }

        std::string resolved = SileroVadEngine::ResolveVadModelPath(tmpDir.string());
        REQUIRE_FALSE(resolved.empty());
        REQUIRE(std::filesystem::path(resolved).filename() == "model.onnx");

        std::filesystem::remove_all(tmpDir);
    }
}

TEST_CASE("ConfigManager persists ASR, Silero VAD, and subtitle preferences", "[Asr][Config]") {
    auto tmpCfg = std::filesystem::temp_directory_path() / "lingua_alpaca_asr_config_test.ini";
    std::error_code ec;
    std::filesystem::remove(tmpCfg, ec);

    {
        ConfigManager cfgMgr(tmpCfg.string());
        cfgMgr.SaveAsrConfig("models/test_sensevoice/model_quant.onnx",
                             "models/test_silero/onnx/model.onnx",
                             1, 4);
        cfgMgr.SaveSubtitlePrefs(1, "en", "zh", false, 22, 90, true);
    }

    ConfigManager reloaded(tmpCfg.string());
    AppConfig loaded = reloaded.GetConfig();
    REQUIRE(loaded.asrModelPath == "models/test_sensevoice/model_quant.onnx");
    REQUIRE(loaded.vadModelPath == "models/test_silero/onnx/model.onnx");
    REQUIRE(loaded.asrExecutionProvider == 1);
    REQUIRE(loaded.asrThreads == 4);
    REQUIRE(loaded.subtitleAudioSource == 1);
    REQUIRE(loaded.subtitleSourceLang == "en");
    REQUIRE(loaded.subtitleTargetLang == "zh");
    REQUIRE(loaded.subtitleBilingual == false);
    REQUIRE(loaded.subtitleFontSize == 22);
    REQUIRE(loaded.subtitleOpacity == 90);
    REQUIRE(loaded.subtitleClickThrough == true);

    std::filesystem::remove(tmpCfg, ec);
}

TEST_CASE("LiveSubtitleService offline PCM pipeline and listener lifecycle", "[Asr][Subtitle]") {
    auto cfgMgr = std::make_shared<ConfigManager>();
    auto modelMgr = std::make_shared<ModelManager>(cfgMgr);
    auto service = modelMgr->GetLiveSubtitleService();
    REQUIRE(service != nullptr);
    REQUIRE_FALSE(service->IsRunning());

    size_t subId = service->AddSubtitleListener([](const SubtitleSegment&) {});
    size_t lvlId = service->AddLevelListener([](float) {});
    size_t stateId = service->AddStateListener([](bool, const std::string&) {});
    REQUIRE(subId > 0);
    REQUIRE(lvlId > 0);
    REQUIRE(stateId > 0);

    // Construct synthetic PCM: 0.3s silence + 1.0s tone + 0.8s silence
    std::vector<float> pcm(4800, 0.0f);
    auto tone = MakeSineWave(16000, 350.0, 1.0, 0.15f);
    pcm.insert(pcm.end(), tone.begin(), tone.end());
    pcm.insert(pcm.end(), 12800, 0.0f);

    SubtitleSessionOptions opts;
    opts.enableTranslation = false;
    auto segs = service->ProcessOfflinePcm(pcm, opts);
    // Without loaded ASR model on disk, segmentation runs cleanly without crashing and emits 0 segments
    REQUIRE(segs.empty());

    service->RemoveSubtitleListener(subId);
    service->RemoveLevelListener(lvlId);
    service->RemoveStateListener(stateId);
}

TEST_CASE("LiveSubtitleService punctuation-guided early split and energy valley cut", "[Asr][Subtitle]") {
    SECTION("Splits English multi-sentence text at sentence boundary") {
        std::string s = "Defaults to meaning log base 2. So this can sometimes be confusing";
        size_t pos = LiveSubtitleService::FindSentenceSplitIndex(s);
        REQUIRE(pos != std::string::npos);
        REQUIRE(s.substr(0, pos) == "Defaults to meaning log base 2.");
    }

    SECTION("Splits Chinese multi-sentence text at full-width punctuation") {
        std::string s = "我们先看第一个例子。接下来讨论第二个问题";
        size_t pos = LiveSubtitleService::FindSentenceSplitIndex(s);
        REQUIRE(pos != std::string::npos);
        REQUIRE(s.substr(0, pos) == "我们先看第一个例子。");
    }

    SECTION("Does not split on decimals, abbreviations, or trailing-less periods") {
        REQUIRE(LiveSubtitleService::FindSentenceSplitIndex("The value is 3.14 and growing") == std::string::npos);
        REQUIRE(LiveSubtitleService::FindSentenceSplitIndex("Dr. Smith visited the U.S. yesterday") == std::string::npos);
        REQUIRE(LiveSubtitleService::FindSentenceSplitIndex("Hello world.") == std::string::npos);
        REQUIRE(LiveSubtitleService::FindSentenceSplitIndex("Build llama.cpp locally now") == std::string::npos);
    }

    SECTION("Commits up to the last completed sentence when multiple sentences appear") {
        std::string s = "First sentence. Second sentence! And then third part";
        size_t pos = LiveSubtitleService::FindSentenceSplitIndex(s);
        REQUIRE(pos != std::string::npos);
        REQUIRE(s.substr(0, pos) == "First sentence. Second sentence!");
    }

    SECTION("FindBestAudioCutPoint snaps into low-energy silence valley") {
        // 1.0s tone + 0.12s silence (valley at 16000..17920) + 1.0s tone
        auto part1 = MakeSineWave(16000, 400.0, 1.0, 0.2f);
        std::vector<float> valley(1920, 0.0f);
        auto part2 = MakeSineWave(16000, 400.0, 1.0, 0.2f);

        std::vector<float> pcm;
        pcm.insert(pcm.end(), part1.begin(), part1.end());
        pcm.insert(pcm.end(), valley.begin(), valley.end());
        pcm.insert(pcm.end(), part2.begin(), part2.end());

        // Even with slightly off ratio (0.45 -> sample ~15264), it should snap inside [16000, 17920]
        size_t cut = LiveSubtitleService::FindBestAudioCutPoint(pcm, 0.45);
        REQUIRE(cut >= 16000);
        REQUIRE(cut <= 17920);
    }

    SECTION("Clause soft split splits long sentences on comma/semicolon while ignoring numbers") {
        std::string s = "When the system receives audio, it starts transcribing right away";
        REQUIRE(LiveSubtitleService::FindSentenceSplitIndex(s, false) == std::string::npos);
        size_t pos = LiveSubtitleService::FindSentenceSplitIndex(s, true);
        REQUIRE(pos != std::string::npos);
        REQUIRE(s.substr(0, pos) == "When the system receives audio,");

        std::string zh = "当我们收到连续的语音输入，系统会在从句处平滑切分";
        size_t zhPos = LiveSubtitleService::FindSentenceSplitIndex(zh, true);
        REQUIRE(zhPos != std::string::npos);
        REQUIRE(zh.substr(0, zhPos) == "当我们收到连续的语音输入，");

        // Formatted numbers like 1,000 must not trigger a clause split
        std::string numStr = "The total count reached 1,000 items today";
        REQUIRE(LiveSubtitleService::FindSentenceSplitIndex(numStr, true) == std::string::npos);
    }

    SECTION("CTC token timestamps cut accurately even when speech rate is highly non-uniform") {
        // 0.6s tone + 0.12s silence (9600..11520, i.e., 600..720ms) + 2.4s tone
        auto part1 = MakeSineWave(16000, 400.0, 0.6, 0.2f);
        std::vector<float> valley(1920, 0.0f);
        auto part2 = MakeSineWave(16000, 400.0, 2.4, 0.2f);

        std::vector<float> pcm;
        pcm.insert(pcm.end(), part1.begin(), part1.end());
        pcm.insert(pcm.end(), valley.begin(), valley.end());
        pcm.insert(pcm.end(), part2.begin(), part2.end());

        // Character ratio would falsely guess ~0.5 (sample ~25000), but CTC spans say boundary is at 600..720ms
        std::vector<AsrTokenSpan> spans = {
            {0, 18, 60, 600},
            {18, 36, 720, 3000}
        };
        size_t cut = LiveSubtitleService::FindBestAudioCutPointWithSpans(pcm, 18, 36, spans);
        REQUIRE(cut >= 9600);
        REQUIRE(cut <= 11520);
    }

    SECTION("FindTailEnergyValley locates silence valley near end of long buffer") {
        // 2.0s tone + 0.1s silence (32000..33600) + 0.4s tone (total 2.5s = 40000 samples)
        auto part1 = MakeSineWave(16000, 380.0, 2.0, 0.2f);
        std::vector<float> valley(1600, 0.0f);
        auto part2 = MakeSineWave(16000, 380.0, 0.4, 0.2f);

        std::vector<float> pcm;
        pcm.insert(pcm.end(), part1.begin(), part1.end());
        pcm.insert(pcm.end(), valley.begin(), valley.end());
        pcm.insert(pcm.end(), part2.begin(), part2.end());

        size_t cut = LiveSubtitleService::FindTailEnergyValley(pcm, 16000 * 800 / 1000);
        REQUIRE(cut >= 32000);
        REQUIRE(cut <= 33600);
    }
}

TEST_CASE("SenseVoiceAsrEngine DecodeCtcTokensWithTimestamps tracks exact frame spans", "[Asr][SenseVoice]") {
    std::vector<std::string> vocab = {
        "<blank>", "<|en|>", "<|NEUTRAL|>", "<|Speech|>", "<|withitn|>",
        "\xE2\x96\x81Hello", ".", "\xE2\x96\x81world"
    };
    // 4 prefix metadata frames (0..3), then speech:
    // frame 4..5: "▁Hello" (0..120ms), frame 6: blank, frame 7: "." (180..240ms), frame 8..9: blank, frame 10..11: "▁world" (360..480ms)
    std::vector<int> ids = {1, 2, 3, 4, 5, 5, 0, 6, 0, 0, 7, 7};
    std::string lang;
    std::vector<AsrTokenSpan> spans;
    std::string text = SenseVoiceAsrEngine::DecodeCtcTokensWithTimestamps(ids, vocab, 4, 60, lang, spans);

    REQUIRE(lang == "en");
    REQUIRE(text == "Hello. world");
    REQUIRE(spans.size() == 3);
    REQUIRE(text.substr(spans[0].byteStart, spans[0].byteEnd - spans[0].byteStart) == "Hello");
    REQUIRE(spans[0].startMs == 0);
    REQUIRE(spans[0].endMs == 120);
    REQUIRE(text.substr(spans[1].byteStart, spans[1].byteEnd - spans[1].byteStart) == ".");
    REQUIRE(spans[1].startMs == 180);
    REQUIRE(spans[1].endMs == 240);
    REQUIRE(text.substr(spans[2].byteStart, spans[2].byteEnd - spans[2].byteStart) == " world");
    REQUIRE(spans[2].startMs == 360);
    REQUIRE(spans[2].endMs == 480);
}

TEST_CASE("LiveSubtitleService skips LLM translation when ASR language matches target language", "[Asr][Subtitle]") {
    // 显式同语种或检出语种一致 -> 跳过翻译
    REQUIRE(LiveSubtitleService::ShouldSkipTranslation("zh", "今天天气不错", LanguageCode::AutoDetect, LanguageCode::Chinese));
    REQUIRE(LiveSubtitleService::ShouldSkipTranslation("ZH", "今天天气不错", LanguageCode::AutoDetect, LanguageCode::TraditionalChinese));
    REQUIRE(LiveSubtitleService::ShouldSkipTranslation("en", "Hello world", LanguageCode::AutoDetect, LanguageCode::English));
    REQUIRE(LiveSubtitleService::ShouldSkipTranslation("", "任意文本", LanguageCode::Chinese, LanguageCode::Chinese));

    // ASR 漏标语种标签时，纯中文文本目标为中文也应通过脚本检测跳过翻译
    REQUIRE(LiveSubtitleService::ShouldSkipTranslation("", "这个方案可以节省算力。", LanguageCode::AutoDetect, LanguageCode::Chinese));

    // 异语种（英->中、日文假名+汉字->中、中->英）必须正常触发翻译
    REQUIRE_FALSE(LiveSubtitleService::ShouldSkipTranslation("en", "This needs translation", LanguageCode::AutoDetect, LanguageCode::Chinese));
    REQUIRE_FALSE(LiveSubtitleService::ShouldSkipTranslation("ja", "今日はいい天気ですね", LanguageCode::AutoDetect, LanguageCode::Chinese));
    REQUIRE_FALSE(LiveSubtitleService::ShouldSkipTranslation("", "今日はいい天気ですね", LanguageCode::AutoDetect, LanguageCode::Chinese));
    REQUIRE_FALSE(LiveSubtitleService::ShouldSkipTranslation("zh", "你好世界", LanguageCode::AutoDetect, LanguageCode::English));
}

TEST_CASE("SenseVoiceAsrEngine filters short non-speech event hallucinations", "[Asr][SenseVoice]") {
    std::vector<std::string> vocab = {
        "<blank>", "<|en|>", "<|NEUTRAL|>", "<|BGM|>", "<|Speech|>", "<|withitn|>",
        "\xE2\x96\x81Thank", "\xE2\x96\x81you", ".",
        "\xE2\x96\x81Welcome", "\xE2\x96\x81to", "\xE2\x96\x81our", "\xE2\x96\x81live", "\xE2\x96\x81show"
    };

    SECTION("Suppresses short hallucination under BGM tag") {
        std::vector<int> ids = {1, 2, 3, 5, 6, 0, 7, 8};
        std::string lang;
        std::string ev;
        std::vector<AsrTokenSpan> spans;
        std::string text = SenseVoiceAsrEngine::DecodeCtcTokensWithTimestamps(ids, vocab, 4, 60, lang, spans, &ev);
        REQUIRE(ev == "BGM");
        REQUIRE(text.empty());
    }

    SECTION("Keeps real long sentence even if BGM tag is present") {
        std::vector<int> ids = {1, 2, 3, 5, 9, 10, 11, 12, 13, 8};
        std::string lang;
        std::string ev;
        std::vector<AsrTokenSpan> spans;
        std::string text = SenseVoiceAsrEngine::DecodeCtcTokensWithTimestamps(ids, vocab, 4, 60, lang, spans, &ev);
        REQUIRE(ev == "BGM");
        REQUIRE(text == "Welcome to our live show.");
    }
}

TEST_CASE("LiveSubtitleService merge_vad merges short segments and splits sentences by CTC timestamps", "[Asr][AudioFile]") {
    SECTION("MergeOfflineSegments combines adjacent fragments within max duration and gap") {
        std::vector<OfflineAudioSegment> raw = {
            {0, 32000, 0, 2000},
            {40000, 80000, 2500, 5000},    // gap 500ms, total 5000ms -> merge
            {92800, 144000, 5800, 9000},   // gap 800ms, total 9000ms -> merge
            {192000, 240000, 12000, 15000} // gap 3000ms > 1200ms -> new segment
        };
        auto merged = LiveSubtitleService::MergeOfflineSegments(raw, 14000, 1200);
        REQUIRE(merged.size() == 2);
        REQUIRE(merged[0].startMs == 0);
        REQUIRE(merged[0].endMs == 9000);
        REQUIRE(merged[1].startMs == 12000);
        REQUIRE(merged[1].endMs == 15000);
    }

    SECTION("SplitRecognizedTextByTimestamps splits multi-sentence merged text with accurate timestamps") {
        std::string text = "First sentence here. Second sentence follows!";
        // "First sentence here." -> [0, 20), " Second sentence follows!" -> [20, 45)
        std::vector<AsrTokenSpan> spans = {
            {0, 20, 100, 2200},
            {20, 45, 2500, 4800}
        };
        auto sentences = LiveSubtitleService::SplitRecognizedTextByTimestamps(text, spans, 10000, 15000);
        REQUIRE(sentences.size() == 2);
        REQUIRE(sentences[0].text == "First sentence here.");
        REQUIRE(sentences[0].startMs == 10100);
        REQUIRE(sentences[0].endMs == 12200);
        REQUIRE(sentences[1].text == "Second sentence follows!");
        REQUIRE(sentences[1].startMs == 12500);
        REQUIRE(sentences[1].endMs == 15000);
    }
}

TEST_CASE("CohereAsrEngine 128-bin Mel frontend, tokenizer decoding, and config persistence", "[Asr][Cohere]") {
    SECTION("ComputeMelFeatures produces normalized [T, 128] features") {
        auto wave = MakeSineWave(16000, 440.0, 1.0, 0.25f);
        std::vector<float> feats;
        int numFrames = 0;
        REQUIRE(CohereAsrEngine::ComputeMelFeatures(wave.data(), wave.size(), feats, numFrames));
        REQUIRE(numFrames == 100);
        REQUIRE(feats.size() == static_cast<size_t>(numFrames) * 128);
        bool allFinite = true;
        for (float v : feats) {
            if (!std::isfinite(v)) {
                allFinite = false;
                break;
            }
        }
        REQUIRE(allFinite);
    }

    SECTION("DecodeTokenIds handles SentencePiece Metaspace, ByteFallback UTF-8, and language tags") {
        std::vector<std::string> vocab = {
            "<unk>", "<|nospeech|>", "<pad>", "<|endoftext|>",
            "<|en|>", "\xE2\x96\x81Hello", ",", "\xE2\x96\x81world", "!",
            "<0xE4>", "<0xB8>", "<0xAD>" // UTF-8 bytes for "中"
        };
        std::string lang;
        std::string enText = CohereAsrEngine::DecodeTokenIds({4, 5, 6, 7, 8}, vocab, lang);
        REQUIRE(lang == "en");
        REQUIRE(enText == "Hello, world!");

        std::string zhText = CohereAsrEngine::DecodeTokenIds({9, 10, 11}, vocab, lang);
        REQUIRE(zhText == "\xE4\xB8\xAD");

        std::string noSpeech = CohereAsrEngine::DecodeTokenIds({1, 5}, vocab, lang);
        REQUIRE(noSpeech.empty());
    }

    SECTION("ResolveModelFiles reports missing tokenizer/config clearly") {
        auto tmpDir = std::filesystem::temp_directory_path() / "lingua_alpaca_cohere_missing_test";
        std::error_code ec;
        std::filesystem::remove_all(tmpDir, ec);
        std::filesystem::create_directories(tmpDir, ec);

        CohereAsrEngine::ResolvedModelFiles files;
        std::string err;
        REQUIRE_FALSE(CohereAsrEngine::ResolveModelFiles(tmpDir.string(), files, err));
        REQUIRE(err.find("tokenizer.json") != std::string::npos);
        REQUIRE(err.find("config.json") != std::string::npos);

        std::filesystem::remove_all(tmpDir, ec);
    }

    SECTION("ConfigManager persists asrEngineType and cohereAsrModelPath independently") {
        auto tmpCfg = std::filesystem::temp_directory_path() / "lingua_alpaca_cohere_cfg_test.ini";
        std::error_code ec;
        std::filesystem::remove(tmpCfg, ec);

        {
            ConfigManager mgr(tmpCfg.string());
            std::string cohereDir = "models/my-cohere-nano-ONNX";
            mgr.SaveAsrConfig("models/sv/model_quant.onnx", "models/vad/model.onnx", 0, 4, 1, &cohereDir);
        }

        ConfigManager reloaded(tmpCfg.string());
        AppConfig cfg = reloaded.GetConfig();
        REQUIRE(cfg.asrEngineType == 1);
        REQUIRE(cfg.asrModelPath == "models/sv/model_quant.onnx");
        REQUIRE(cfg.cohereAsrModelPath == "models/my-cohere-nano-ONNX");

        std::filesystem::remove(tmpCfg, ec);
    }

    SECTION("ExtractWordBoundariesMs detects 10ms word boundary peaks and guides audio cut") {
        // 100 frames (1000ms), peak at frame 35 (350ms) and frame 72 (720ms)
        std::vector<float> logits(200, 0.0f);
        for (size_t f = 0; f < 100; ++f) {
            logits[f * 2] = 4.0f;     // non-boundary
            logits[f * 2 + 1] = -4.0f;
        }
        logits[35 * 2] = -3.0f; logits[35 * 2 + 1] = 3.0f;
        logits[72 * 2] = -3.0f; logits[72 * 2 + 1] = 3.0f;

        auto bounds = CohereAsrEngine::ExtractWordBoundariesMs(logits.data(), 100);
        REQUIRE(bounds.size() == 2);
        REQUIRE(bounds[0] == 350);
        REQUIRE(bounds[1] == 720);

        // 2.0s audio with silence valley around 720ms (samples 11200..11840)
        auto part1 = MakeSineWave(16000, 400.0, 0.70, 0.2f);
        std::vector<float> valley(640, 0.0f);
        auto part2 = MakeSineWave(16000, 400.0, 1.26, 0.2f);
        std::vector<float> pcm;
        pcm.insert(pcm.end(), part1.begin(), part1.end());
        pcm.insert(pcm.end(), valley.begin(), valley.end());
        pcm.insert(pcm.end(), part2.begin(), part2.end());

        // Approx ratio 0.45 (~900ms) snaps to nearest 10ms boundary 720ms (within 450ms) -> valley [11200, 11840]
        size_t cut = LiveSubtitleService::FindBestAudioCutPointWithSpans(pcm, 18, 40, {}, bounds);
        REQUIRE(cut >= 10880);
        REQUIRE(cut <= 12160);
    }
}

TEST_CASE("LiveSubtitleService stabilizer, dangling-word guard, conjunction split, and cache key", "[Asr][Subtitle]") {
    SECTION("EndsWithDanglingWord guards English negations and function words") {
        REQUIRE(LiveSubtitleService::EndsWithDanglingWord("I do not"));
        REQUIRE(LiveSubtitleService::EndsWithDanglingWord("This model doesn't "));
        REQUIRE(LiveSubtitleService::EndsWithDanglingWord("We are going to"));
        REQUIRE(LiveSubtitleService::EndsWithDanglingWord("Looking at the"));
        REQUIRE(LiveSubtitleService::EndsWithDanglingWord("Works well and"));
        // 中文悬空词与否定词保护
        REQUIRE(LiveSubtitleService::EndsWithDanglingWord("我觉得这个方案没有"));
        REQUIRE(LiveSubtitleService::EndsWithDanglingWord("今天我们不"));
        REQUIRE(LiveSubtitleService::EndsWithDanglingWord("我想要找一个非常"));
        REQUIRE(LiveSubtitleService::EndsWithDanglingWord("这个问题因为"));

        REQUIRE_FALSE(LiveSubtitleService::EndsWithDanglingWord("This model works well"));
        REQUIRE_FALSE(LiveSubtitleService::EndsWithDanglingWord("I do not agree."));
        REQUIRE_FALSE(LiveSubtitleService::EndsWithDanglingWord("今天天气很好"));
        REQUIRE_FALSE(LiveSubtitleService::EndsWithDanglingWord("我觉得没有。"));
        REQUIRE_FALSE(LiveSubtitleService::EndsWithDanglingWord(""));
    }

    SECTION("FindSentenceSplitIndex supports early comma split and conjunction split") {
        // 逗号早切（前缀 >= 12B 且后文 >= 4 非空字符）
        std::string commaSent = "In this case, we can move fast";
        size_t pos = LiveSubtitleService::FindSentenceSplitIndex(commaSent, true, false);
        REQUIRE(pos != std::string::npos);
        REQUIRE(commaSent.substr(0, pos) == "In this case,");

        // 无标点长句在从属连词前软切（连词留给下一句）
        std::string conjSent = "We trained this model yesterday because the old one was too slow";
        REQUIRE(LiveSubtitleService::FindSentenceSplitIndex(conjSent, true, false) == std::string::npos);
        size_t conjPos = LiveSubtitleService::FindSentenceSplitIndex(conjSent, true, true);
        REQUIRE(conjPos != std::string::npos);
        REQUIRE(conjSent.substr(0, conjPos) == "We trained this model yesterday ");
        REQUIRE(conjSent.substr(conjPos).rfind("because ", 0) == 0);

        // 中文无标点长句在连词前软切
        std::string zhConjSent = "我们昨天训练了这个模型但是旧版本速度太慢了";
        size_t zhPos = LiveSubtitleService::FindSentenceSplitIndex(zhConjSent, true, true);
        REQUIRE(zhPos != std::string::npos);
        REQUIRE(zhConjSent.substr(0, zhPos) == "我们昨天训练了这个模型");
        REQUIRE(zhConjSent.substr(zhPos) == "但是旧版本速度太慢了");
    }

    SECTION("StripBoundaryOverlap deduplicates repeated words across cut boundaries") {
        REQUIRE(LiveSubtitleService::StripBoundaryOverlap("In this case,", "case, we can move fast") == "we can move fast");
        REQUIRE(LiveSubtitleService::StripBoundaryOverlap("We trained this model", "this model works great") == "works great");
        // 不误删长度 < 3 的短词
        REQUIRE(LiveSubtitleService::StripBoundaryOverlap("go to", "to work now") == "to work now");
        // 中文双字边界重叠去重
        REQUIRE(LiveSubtitleService::StripBoundaryOverlap("在这种情况下，", "情况下我们可以继续") == "我们可以继续");
    }

    SECTION("ComputeCommonPrefixLen respects UTF-8 boundaries") {
        REQUIRE(LiveSubtitleService::ComputeCommonPrefixLen("hello world", "hello there") == 6);
        std::string zh1 = "今天天气很好";
        std::string zh2 = "今天天黑了";
        // "今天天" = 9 bytes (3 Chinese characters)
        REQUIRE(LiveSubtitleService::ComputeCommonPrefixLen(zh1, zh2) == 9);
    }

    SECTION("NormalizeTranslationCacheKey normalizes whitespace, case, and trailing punctuation") {
        std::string k1 = LiveSubtitleService::NormalizeTranslationCacheKey("  Hello   World ", LanguageCode::Chinese);
        std::string k2 = LiveSubtitleService::NormalizeTranslationCacheKey("hello world.", LanguageCode::Chinese);
        std::string k3 = LiveSubtitleService::NormalizeTranslationCacheKey("hello world.", LanguageCode::Japanese);
        REQUIRE(k1 == k2);
        REQUIRE(k1 != k3);

        std::string z1 = LiveSubtitleService::NormalizeTranslationCacheKey("你好世界", LanguageCode::English);
        std::string z2 = LiveSubtitleService::NormalizeTranslationCacheKey("你好世界。", LanguageCode::English);
        REQUIRE(z1 == z2);
    }
}

TEST_CASE("CohereAsrEngine live inference with local ONNX model", "[.][CohereLive]") {
    const std::string modelDir = "/Users/qizhi/Programs/models/cohere-transcribe-2.0-nano-ONNX";
    REQUIRE(std::filesystem::exists(modelDir));

    CohereAsrEngine engine;
    AsrConfig cfg;
    cfg.modelPath = modelDir;
    cfg.threads = 4;
    REQUIRE(engine.Initialize(cfg));
    REQUIRE(engine.IsLoaded());

    if (std::filesystem::exists("/tmp/cohere_test_en.wav")) {
        auto enAudio = AudioFileDecoder::DecodeTo16kMono("/tmp/cohere_test_en.wav");
        REQUIRE(enAudio.success);
        auto rAuto = engine.Transcribe(enAudio.pcm16k.data(), enAudio.pcm16k.size(), 16000, "auto");
        WARN("EN (auto) [" << rAuto.elapsedMs << "ms] lang=" << rAuto.detectedLanguage << " text=" << rAuto.text);
        REQUIRE(rAuto.success);
        REQUIRE_FALSE(rAuto.text.empty());

        auto rEn = engine.Transcribe(enAudio.pcm16k.data(), enAudio.pcm16k.size(), 16000, "en");
        WARN("EN (en)   [" << rEn.elapsedMs << "ms] lang=" << rEn.detectedLanguage << " text=" << rEn.text);
        REQUIRE(rEn.success);
        REQUIRE_FALSE(rEn.text.empty());
    }

    if (std::filesystem::exists("/tmp/cohere_test_zh.wav")) {
        auto zhAudio = AudioFileDecoder::DecodeTo16kMono("/tmp/cohere_test_zh.wav");
        REQUIRE(zhAudio.success);
        auto rAuto = engine.Transcribe(zhAudio.pcm16k.data(), zhAudio.pcm16k.size(), 16000, "auto");
        WARN("ZH (auto) [" << rAuto.elapsedMs << "ms] lang=" << rAuto.detectedLanguage << " text=" << rAuto.text);
        REQUIRE(rAuto.success);
        REQUIRE_FALSE(rAuto.text.empty());

        auto rZh = engine.Transcribe(zhAudio.pcm16k.data(), zhAudio.pcm16k.size(), 16000, "zh");
        WARN("ZH (zh)   [" << rZh.elapsedMs << "ms] lang=" << rZh.detectedLanguage << " text=" << rZh.text);
        REQUIRE(rZh.success);
        REQUIRE_FALSE(rZh.text.empty());
    }
}

TEST_CASE("AudioFileDecoder decodes stereo 48kHz WAV and offline VAD segments speech", "[Asr][AudioFile]") {
    auto tmpWav = std::filesystem::temp_directory_path() / "lingua_alpaca_test_48k_stereo.wav";

    // Generate a valid 48kHz stereo 16-bit PCM WAV: 0.4s silence + 0.8s 440Hz tone + 0.7s silence + 0.8s 520Hz tone + 0.4s silence
    constexpr uint32_t kSr = 48000;
    constexpr uint16_t kCh = 2;
    auto makeMono = [&](double sec, double freq, float amp) {
        size_t n = static_cast<size_t>(kSr * sec);
        std::vector<int16_t> out(n * kCh, 0);
        for (size_t i = 0; i < n; ++i) {
            float v = (freq > 0.0) ? (amp * static_cast<float>(std::sin(2.0 * kTestPi * freq * i / kSr))) : 0.0f;
            int16_t s = static_cast<int16_t>(std::clamp(v, -1.0f, 1.0f) * 32767.0f);
            out[i * 2] = s;
            out[i * 2 + 1] = s;
        }
        return out;
    };

    std::vector<int16_t> samples;
    auto append = [&](const std::vector<int16_t>& v) { samples.insert(samples.end(), v.begin(), v.end()); };
    append(makeMono(0.4, 0.0, 0.0f));
    append(makeMono(0.8, 440.0, 0.25f));
    append(makeMono(0.7, 0.0, 0.0f));
    append(makeMono(0.8, 520.0, 0.25f));
    append(makeMono(0.4, 0.0, 0.0f));

    uint32_t dataBytes = static_cast<uint32_t>(samples.size() * sizeof(int16_t));
    uint32_t riffSize = 36 + dataBytes;
    uint32_t byteRate = kSr * kCh * 2;
    uint16_t blockAlign = kCh * 2;
    uint16_t bitsPerSample = 16;
    uint16_t pcmFmt = 1;
    uint32_t fmtSize = 16;

    {
        std::ofstream ofs(tmpWav, std::ios::binary);
        ofs.write("RIFF", 4);
        ofs.write(reinterpret_cast<const char*>(&riffSize), 4);
        ofs.write("WAVE", 4);
        ofs.write("fmt ", 4);
        ofs.write(reinterpret_cast<const char*>(&fmtSize), 4);
        ofs.write(reinterpret_cast<const char*>(&pcmFmt), 2);
        ofs.write(reinterpret_cast<const char*>(&kCh), 2);
        ofs.write(reinterpret_cast<const char*>(&kSr), 4);
        ofs.write(reinterpret_cast<const char*>(&byteRate), 4);
        ofs.write(reinterpret_cast<const char*>(&blockAlign), 2);
        ofs.write(reinterpret_cast<const char*>(&bitsPerSample), 2);
        ofs.write("data", 4);
        ofs.write(reinterpret_cast<const char*>(&dataBytes), 4);
        ofs.write(reinterpret_cast<const char*>(samples.data()), dataBytes);
    }

    DecodedAudio wavRes = AudioFileDecoder::DecodeWavFallback(tmpWav.string());
    REQUIRE(wavRes.success);
    REQUIRE(wavRes.sampleRate == 16000);
    REQUIRE(wavRes.durationMs == Approx(3100).margin(80));

    DecodedAudio nativeRes = AudioFileDecoder::DecodeTo16kMono(tmpWav.string());
    REQUIRE(nativeRes.success);
    REQUIRE(nativeRes.sampleRate == 16000);
    REQUIRE(nativeRes.durationMs == Approx(3100).margin(80));

    // Offline VAD segmentation should cleanly detect 2 distinct utterances
    auto segs = LiveSubtitleService::SegmentAudioOffline(nativeRes.pcm16k, nullptr, 0.45f, 500, 14000);
    REQUIRE(segs.size() == 2);
    REQUIRE(segs[0].startMs < 500);
    REQUIRE(segs[0].endMs > 1100);
    REQUIRE(segs[1].startMs > 1500);
    REQUIRE(segs[1].endMs > 2500);

    REQUIRE(LiveSubtitleService::FormatMsClock(0) == "00:00:00");
    REQUIRE(LiveSubtitleService::FormatMsClock(3661000) == "01:01:01");

    // Verify native AudioPlayerService loads the same WAV and reports accurate duration
    AudioPlayerService player;
    REQUIRE(player.LoadFile(tmpWav.string()));
    REQUIRE(player.IsLoaded());
    REQUIRE_FALSE(player.IsPlaying());
    REQUIRE(player.GetDurationMs() == Approx(3100).margin(100));
    player.SeekMs(1500);
    player.Stop();
    player.Unload();
    REQUIRE_FALSE(player.IsLoaded());

    std::error_code ec;
    std::filesystem::remove(tmpWav, ec);
}
