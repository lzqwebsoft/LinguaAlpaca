#pragma execution_character_set("utf-8")
#include "ModelManager.hpp"
#include "I18n.hpp"
#include "engine/DocLayoutEngine.hpp"
#include "engine/SenseVoiceAsrEngine.hpp"
#include "engine/CohereAsrEngine.hpp"
#include "engine/SileroVadEngine.hpp"
#include "core/document/DocumentPipeline.hpp"
#include "core/subtitle/LiveSubtitleService.hpp"

#include <iostream>
#include <filesystem>
#include <wx/filefn.h>

namespace LinguaAlpaca {

	static bool FileExists(const std::string& path) {
		if (path.empty()) return false;
		try {
			return std::filesystem::exists(path);
		}
		catch (...) {
			return wxFileExists(wxString::FromUTF8(path));
		}
	}

	static std::string ResolveConfiguredAsrPath(const AppConfig& appConfig, std::string& outErr) {
		outErr.clear();
		if (appConfig.asrEngineType == 1) {
			CohereAsrEngine::ResolvedModelFiles files;
			if (CohereAsrEngine::ResolveModelFiles(appConfig.cohereAsrModelPath, files, outErr)) {
				return files.rootDir;
			}
			for (const auto& cand : ModelPresets::CohereAsr::DefaultCandidatePaths()) {
				std::string tmpErr;
				if (CohereAsrEngine::ResolveModelFiles(cand, files, tmpErr)) {
					outErr.clear();
					return files.rootDir;
				}
			}
			return {};
		}

		std::string resolved = SenseVoiceAsrEngine::ResolveModelPath(appConfig.asrModelPath);
		if (resolved.empty()) {
			for (const auto& cand : ModelPresets::Asr::DefaultCandidatePaths()) {
				resolved = SenseVoiceAsrEngine::ResolveModelPath(cand);
				if (!resolved.empty()) break;
			}
		}
		return resolved;
	}

	std::shared_ptr<IAsrEngine> ModelManager::GetAsrEngine() const {
		std::lock_guard<std::mutex> lock(m_asrEngineMutex);
		return m_asrEngine;
	}

	ModelManager::ModelManager(std::shared_ptr<ConfigManager> configManager)
		: m_configManager(std::move(configManager)),
		  m_aliveToken(std::make_shared<std::atomic<bool>>(true)) {
		m_transServer = std::make_shared<LlamaServer>();
		m_ocrServer = std::make_shared<LlamaServer>();
		m_transClient = std::make_shared<LlamaClient>(m_transServer);
		m_ocrClient = std::make_shared<LlamaClient>(m_ocrServer);
		m_dictEngine = std::make_shared<DictEngine>();
		m_layoutEngine = std::make_shared<DocLayoutEngine>();
		m_activeAsrEngineType = (m_configManager && m_configManager->GetConfig().asrEngineType == 1) ? 1 : 0;
		if (m_activeAsrEngineType == 1) {
			m_asrEngine = std::make_shared<CohereAsrEngine>();
		} else {
			m_asrEngine = std::make_shared<SenseVoiceAsrEngine>();
		}
		m_vadEngine = std::make_shared<SileroVadEngine>();

		if (m_configManager) {
			auto cfg = m_configManager->GetConfig();
			std::string dictDir = cfg.dictDirPath;
			if (!dictDir.empty()) {
				m_dictEngine->SetDictDir(dictDir);
			}
			std::string layoutPath = cfg.layoutModelPath;
			std::string resolvedPath = DocLayoutEngine::ResolveLayoutModelPath(layoutPath);
			if (resolvedPath.empty()) {
				// 兜底检测默认相对路径模型
				for (const auto& cand : ModelPresets::DocLayout::DefaultCandidatePaths()) {
					std::string candResolved = DocLayoutEngine::ResolveLayoutModelPath(cand);
					if (!candResolved.empty()) {
						resolvedPath = candResolved;
						break;
					}
				}
			}
			if (!resolvedPath.empty()) {
				m_layoutEngine->Initialize(resolvedPath, cfg.layoutExecutionProvider, cfg.layoutThreads);
			}
		}
	}

	std::shared_ptr<DocumentPipeline> ModelManager::GetDocumentPipeline() {
		std::lock_guard<std::mutex> lock(m_pipelineMutex);
		if (!m_documentPipeline) {
			m_documentPipeline = std::make_shared<DocumentPipeline>(shared_from_this(), m_layoutEngine);
		}
		return m_documentPipeline;
	}

	std::shared_ptr<LiveSubtitleService> ModelManager::GetLiveSubtitleService() {
		std::lock_guard<std::mutex> lock(m_pipelineMutex);
		if (!m_liveSubtitleService) {
			m_liveSubtitleService = std::make_shared<LiveSubtitleService>(shared_from_this());
		}
		return m_liveSubtitleService;
	}

	ModelManager::~ModelManager() {
		if (m_aliveToken) {
			m_aliveToken->store(false);
		}
		StopModel(TargetModelType::None);
	}

	void ModelManager::StopModel(TargetModelType type) {
		{
			std::lock_guard<std::mutex> lock(m_healthCacheMutex);
			if (type == TargetModelType::None) {
				m_healthCache.clear();
			} else {
				m_healthCache.erase(static_cast<int>(type));
			}
		}

		if (type == TargetModelType::Translation || type == TargetModelType::None) {
			++m_transSessionId;
			std::lock_guard<std::mutex> lock(m_transSwitchMutex);
			if (m_transServer && m_transServer->IsAlive()) {
				m_transServer->Stop();
			}
			m_isTransSwitching.store(false, std::memory_order_release);
		}

		if (type == TargetModelType::Ocr || type == TargetModelType::None) {
			++m_ocrSessionId;
			std::lock_guard<std::mutex> lock(m_ocrSwitchMutex);
			if (m_ocrServer && m_ocrServer->IsAlive()) {
				m_ocrServer->Stop();
			}
			m_isOcrSwitching.store(false, std::memory_order_release);
		}

		if (type == TargetModelType::Asr || type == TargetModelType::None) {
			std::shared_ptr<LiveSubtitleService> subService;
			{
				std::lock_guard<std::mutex> lock(m_pipelineMutex);
				subService = m_liveSubtitleService;
			}
			if (subService && subService->IsRunning()) {
				subService->Stop();
			}
			std::lock_guard<std::mutex> lock(m_asrSwitchMutex);
			auto curAsr = GetAsrEngine();
			if (curAsr && curAsr->IsLoaded()) {
				curAsr->Unload();
			}
			if (m_vadEngine && m_vadEngine->IsLoaded()) {
				m_vadEngine->Unload();
			}
			m_isAsrSwitching.store(false, std::memory_order_release);
		}
	}

	bool ModelManager::IsSwitching(TargetModelType type) const {
		if (type == TargetModelType::Translation) {
			return m_isTransSwitching.load(std::memory_order_acquire);
		}
		if (type == TargetModelType::Ocr) {
			return m_isOcrSwitching.load(std::memory_order_acquire);
		}
		if (type == TargetModelType::Asr) {
			return m_isAsrSwitching.load(std::memory_order_acquire);
		}
		return m_isTransSwitching.load(std::memory_order_acquire) ||
			   m_isOcrSwitching.load(std::memory_order_acquire) ||
			   m_isAsrSwitching.load(std::memory_order_acquire);
	}

	void ModelManager::EnsureModelAsync(
		TargetModelType type,
		std::function<void(const std::string& statusMsg)> onProgress,
		std::function<void(bool success, const ServerStatusInfo& info)> onComplete) {

		if (type == TargetModelType::None) {
			if (onComplete) {
				ServerStatusInfo info;
				info.state = ServerHealthState::Offline;
				info.message = TR_STD("core.model.unspecified");
				onComplete(false, info);
			}
			return;
		}

		auto appConfig = m_configManager ? m_configManager->GetConfig() : AppConfig{};

		if (type == TargetModelType::Translation) {
			std::string targetModelPath = appConfig.modelPath;
			if (targetModelPath.empty() || !FileExists(targetModelPath)) {
				ServerStatusInfo info;
				info.state = ServerHealthState::Unconfigured;
				info.message = TR_STD("core.model.trans_missing");
				info.activeType = type;
				if (onComplete) onComplete(false, info);
				return;
			}

			ServerConfig serverConfig;
			serverConfig.modelPath = targetModelPath;
			serverConfig.ngl = appConfig.gpuLayers;
			serverConfig.port = appConfig.translationPort;
			serverConfig.ctxSize = appConfig.translationCtxSize;
			serverConfig.threads = appConfig.translationThreads;
			serverConfig.parallel = (std::clamp)(appConfig.transParallel, 1, 4);

			// 若已在运行且配置一致且健康，直接返回
			if (m_transServer->IsAlive() && !m_isTransSwitching.load()) {
				ServerStatusInfo probeInfo;
				if (m_transServer->QueryHealth(probeInfo) && probeInfo.state == ServerHealthState::Ready) {
					auto curCfg = m_transServer->GetConfig();
					if (curCfg.modelPath == serverConfig.modelPath &&
						curCfg.ngl == serverConfig.ngl &&
						curCfg.port == serverConfig.port &&
						curCfg.ctxSize == serverConfig.ctxSize &&
						curCfg.threads == serverConfig.threads &&
						curCfg.parallel == serverConfig.parallel) {
						probeInfo.activeType = type;
						probeInfo.currentModel = targetModelPath;
						probeInfo.port = m_transServer->GetPort();
						probeInfo.baseUrl = m_transServer->GetBaseUrl();
						if (onComplete) onComplete(true, probeInfo);
						return;
					}
				}
			}

			uint64_t sessionId = ++m_transSessionId;
			m_isTransSwitching.store(true, std::memory_order_release);
			auto aliveToken = m_aliveToken;

			std::thread([this, aliveToken, sessionId, type, serverConfig, onProgress, onComplete]() {
				std::lock_guard<std::mutex> lock(m_transSwitchMutex);

				if (!aliveToken->load() || sessionId != m_transSessionId.load(std::memory_order_acquire)) {
					return;
				}

				if (onProgress) {
					onProgress(TR_STD("core.model.trans_starting"));
				}

				std::function<bool()> shouldAbort = [this, aliveToken, sessionId]() -> bool {
					return !aliveToken->load() || sessionId != m_transSessionId.load(std::memory_order_acquire);
				};

				bool ok = m_transServer->EnsureModelRunning(serverConfig, onProgress, shouldAbort);

				if (!aliveToken->load() || sessionId != m_transSessionId.load(std::memory_order_acquire)) {
					return;
				}

				ServerStatusInfo finalInfo;
				finalInfo.activeType = type;
				finalInfo.currentModel = serverConfig.modelPath;
				finalInfo.port = m_transServer->GetPort();
				finalInfo.baseUrl = m_transServer->GetBaseUrl();

				if (ok) {
					m_transClient->SetServer(m_transServer);
					finalInfo.state = ServerHealthState::Ready;
					finalInfo.message = TR_STD("core.model.trans_ready");
				}
				else {
					finalInfo.state = ServerHealthState::Error;
					finalInfo.message = TR_STD("core.model.trans_timeout");
				}

				m_isTransSwitching.store(false, std::memory_order_release);

				if (aliveToken->load() && onComplete) {
					onComplete(ok, finalInfo);
				}
			}).detach();
		}
		else if (type == TargetModelType::Ocr) {
			std::string targetModelPath = appConfig.ocrModelPath;
			std::string targetMmprojPath = appConfig.ocrMmprojPath;
			if (targetModelPath.empty() || !FileExists(targetModelPath) ||
				targetMmprojPath.empty() || !FileExists(targetMmprojPath)) {
				ServerStatusInfo info;
				info.state = ServerHealthState::Unconfigured;
				info.message = TR_STD("core.model.ocr_missing");
				info.activeType = type;
				if (onComplete) onComplete(false, info);
				return;
			}

			ServerConfig serverConfig;
			serverConfig.modelPath = targetModelPath;
			serverConfig.mmprojPath = targetMmprojPath;
			serverConfig.mmprojOffload = appConfig.ocrMmprojOffload;
			serverConfig.ngl = appConfig.ocrGpuLayers;
			serverConfig.port = appConfig.ocrPort;
			serverConfig.ctxSize = appConfig.ocrCtxSize;
			serverConfig.threads = appConfig.ocrThreads;
			serverConfig.parallel = (std::clamp)(appConfig.ocrParallel, 1, 4);

			// 若已在运行且配置一致且健康，直接返回
			if (m_ocrServer->IsAlive() && !m_isOcrSwitching.load()) {
				ServerStatusInfo probeInfo;
				if (m_ocrServer->QueryHealth(probeInfo) && probeInfo.state == ServerHealthState::Ready) {
					auto curCfg = m_ocrServer->GetConfig();
					if (curCfg.modelPath == serverConfig.modelPath &&
						curCfg.mmprojPath == serverConfig.mmprojPath &&
						curCfg.mmprojOffload == serverConfig.mmprojOffload &&
						curCfg.ngl == serverConfig.ngl &&
						curCfg.port == serverConfig.port &&
						curCfg.ctxSize == serverConfig.ctxSize &&
						curCfg.threads == serverConfig.threads &&
						curCfg.parallel == serverConfig.parallel) {
						probeInfo.activeType = type;
						probeInfo.currentModel = targetModelPath;
						probeInfo.port = m_ocrServer->GetPort();
						probeInfo.baseUrl = m_ocrServer->GetBaseUrl();
						if (onComplete) onComplete(true, probeInfo);
						return;
					}
				}
			}

			uint64_t sessionId = ++m_ocrSessionId;
			m_isOcrSwitching.store(true, std::memory_order_release);
			auto aliveToken = m_aliveToken;

			std::thread([this, aliveToken, sessionId, type, serverConfig, onProgress, onComplete]() {
				std::lock_guard<std::mutex> lock(m_ocrSwitchMutex);

				if (!aliveToken->load() || sessionId != m_ocrSessionId.load(std::memory_order_acquire)) {
					return;
				}

				if (onProgress) {
					onProgress(TR_STD("core.model.ocr_starting"));
				}

				std::function<bool()> shouldAbort = [this, aliveToken, sessionId]() -> bool {
					return !aliveToken->load() || sessionId != m_ocrSessionId.load(std::memory_order_acquire);
				};

				bool ok = m_ocrServer->EnsureModelRunning(serverConfig, onProgress, shouldAbort);

				if (!aliveToken->load() || sessionId != m_ocrSessionId.load(std::memory_order_acquire)) {
					return;
				}

				ServerStatusInfo finalInfo;
				finalInfo.activeType = type;
				finalInfo.currentModel = serverConfig.modelPath;
				finalInfo.port = m_ocrServer->GetPort();
				finalInfo.baseUrl = m_ocrServer->GetBaseUrl();

				if (ok) {
					m_ocrClient->SetServer(m_ocrServer);
					finalInfo.state = ServerHealthState::Ready;
					finalInfo.message = TR_STD("core.model.ocr_ready");
				}
				else {
					finalInfo.state = ServerHealthState::Error;
					finalInfo.message = TR_STD("core.model.ocr_timeout");
				}

				m_isOcrSwitching.store(false, std::memory_order_release);

				if (aliveToken->load() && onComplete) {
					onComplete(ok, finalInfo);
				}
			}).detach();
		}
		else if (type == TargetModelType::DocLayout) {
			std::string targetModelPath = appConfig.layoutModelPath;
			std::string resolvedPath = DocLayoutEngine::ResolveLayoutModelPath(targetModelPath);
			if (resolvedPath.empty()) {
				for (const auto& cand : ModelPresets::DocLayout::DefaultCandidatePaths()) {
					resolvedPath = DocLayoutEngine::ResolveLayoutModelPath(cand);
					if (!resolvedPath.empty()) {
						break;
					}
				}
			}

			if (resolvedPath.empty()) {
				ServerStatusInfo info;
				info.state = ServerHealthState::Unconfigured;
				info.message = TR_STD("core.model.layout_missing");
				info.activeType = type;
				if (onComplete) onComplete(false, info);
				return;
			}

			if (m_layoutEngine && m_layoutEngine->IsLoaded() && m_layoutEngine->GetModelPath() == resolvedPath) {
				ServerStatusInfo info;
				info.state = ServerHealthState::Ready;
				info.message = TR_STD("core.model.layout_ready");
				info.activeType = type;
				info.currentModel = resolvedPath;
				if (onComplete) onComplete(true, info);
				return;
			}

			auto aliveToken = m_aliveToken;
			std::thread([this, aliveToken, resolvedPath, appConfig, type, onProgress, onComplete]() {
				if (!aliveToken->load()) return;
				if (onProgress) {
					onProgress(TR_STD("core.model.layout_loading"));
				}

				bool ok = m_layoutEngine->Initialize(resolvedPath, appConfig.layoutExecutionProvider, appConfig.layoutThreads);

				ServerStatusInfo finalInfo;
				finalInfo.activeType = type;
				finalInfo.currentModel = resolvedPath;
				if (ok) {
					finalInfo.state = ServerHealthState::Ready;
					finalInfo.message = TR_STD("core.model.layout_loaded");
				} else {
					finalInfo.state = ServerHealthState::Error;
					finalInfo.message = TR_FMT_STD("core.model.layout_failed", m_layoutEngine->GetLastError());
				}

				{
					std::lock_guard<std::mutex> lock(m_healthCacheMutex);
					m_healthCache[static_cast<int>(type)] = { finalInfo, std::chrono::steady_clock::now() };
				}

				if (aliveToken->load() && onComplete) {
					onComplete(ok, finalInfo);
				}
			}).detach();
		}
		else if (type == TargetModelType::Asr) {
			const char* asrName = ModelPresets::ActiveAsrShortName(appConfig.asrEngineType);
			std::string resolveErr;
			std::string resolvedAsrPath = ResolveConfiguredAsrPath(appConfig, resolveErr);

			if (resolvedAsrPath.empty()) {
				ServerStatusInfo info;
				info.state = ServerHealthState::Unconfigured;
				info.message = resolveErr.empty() ? TR_FMT_STD("core.model.asr_missing", asrName) : resolveErr;
				info.activeType = type;
				if (onComplete) onComplete(false, info);
				return;
			}

			std::string resolvedVadPath = SileroVadEngine::ResolveVadModelPath(appConfig.vadModelPath);
			if (resolvedVadPath.empty() && appConfig.vadModelPath == ModelPresets::Vad::kDefaultModelPath) {
				for (const auto& cand : ModelPresets::Vad::DefaultCandidatePaths()) {
					resolvedVadPath = SileroVadEngine::ResolveVadModelPath(cand);
					if (!resolvedVadPath.empty()) break;
				}
			}

			auto curAsr = GetAsrEngine();
			bool engineTypeMatches = (m_activeAsrEngineType == appConfig.asrEngineType);
			bool asrReady = engineTypeMatches && curAsr && curAsr->IsLoaded() && curAsr->GetModelPath() == resolvedAsrPath;
			bool vadMatches = resolvedVadPath.empty()
				? (!m_vadEngine || !m_vadEngine->IsLoaded())
				: (m_vadEngine && m_vadEngine->IsLoaded() && m_vadEngine->GetModelPath() == resolvedVadPath);

			if (asrReady && vadMatches && !m_isAsrSwitching.load(std::memory_order_acquire)) {
				ServerStatusInfo info;
				info.state = ServerHealthState::Ready;
				info.message = TR_FMT_STD("core.model.asr_ready", asrName);
				info.activeType = type;
				info.currentModel = resolvedAsrPath;
				if (onComplete) onComplete(true, info);
				return;
			}

			m_isAsrSwitching.store(true, std::memory_order_release);
			auto aliveToken = m_aliveToken;
			std::thread([this, aliveToken, resolvedAsrPath, resolvedVadPath, appConfig, type, onProgress, onComplete]() {
				std::lock_guard<std::mutex> lock(m_asrSwitchMutex);
				if (!aliveToken->load()) return;

				const char* asrName = ModelPresets::ActiveAsrShortName(appConfig.asrEngineType);
				if (onProgress) {
					onProgress(TR_FMT_STD("core.model.asr_loading", asrName));
				}

				// 按显式引擎配置切换/重建 ASR 实例（卸载旧引擎释放内存）
				std::shared_ptr<IAsrEngine> targetEngine;
				{
					std::lock_guard<std::mutex> engLock(m_asrEngineMutex);
					if (!m_asrEngine || m_activeAsrEngineType != appConfig.asrEngineType) {
						if (m_asrEngine) {
							m_asrEngine->Unload();
						}
						m_activeAsrEngineType = (appConfig.asrEngineType == 1) ? 1 : 0;
						if (m_activeAsrEngineType == 1) {
							m_asrEngine = std::make_shared<CohereAsrEngine>();
						} else {
							m_asrEngine = std::make_shared<SenseVoiceAsrEngine>();
						}
					}
					targetEngine = m_asrEngine;
				}

				AsrConfig asrCfg;
				asrCfg.modelPath = resolvedAsrPath;
				asrCfg.executionProvider = appConfig.asrExecutionProvider;
				asrCfg.threads = appConfig.asrThreads;
				asrCfg.useItn = true;

				bool ok = targetEngine && targetEngine->Initialize(asrCfg);

				// 同步加载或卸载 Silero VAD（未配置时不阻塞 ASR，自动降级为能量检测）
				if (m_vadEngine) {
					if (!resolvedVadPath.empty()) {
						m_vadEngine->Initialize(resolvedVadPath, 1);
					} else if (m_vadEngine->IsLoaded()) {
						m_vadEngine->Unload();
					}
				}

				ServerStatusInfo finalInfo;
				finalInfo.activeType = type;
				finalInfo.currentModel = resolvedAsrPath;
				if (ok) {
					finalInfo.state = ServerHealthState::Ready;
					finalInfo.message = TR_FMT_STD("core.model.asr_loaded", asrName);
				} else {
					finalInfo.state = ServerHealthState::Error;
					finalInfo.message = TR_FMT_STD("core.model.asr_failed", asrName, targetEngine ? targetEngine->GetLastError() : "unknown");
				}

				{
					std::lock_guard<std::mutex> cacheLock(m_healthCacheMutex);
					m_healthCache[static_cast<int>(type)] = { finalInfo, std::chrono::steady_clock::now() };
				}

				m_isAsrSwitching.store(false, std::memory_order_release);

				if (aliveToken->load() && onComplete) {
					onComplete(ok, finalInfo);
				}
			}).detach();
		}
	}

	void ModelManager::StopModelAsync(TargetModelType type, std::function<void()> onComplete) {
		auto aliveToken = m_aliveToken;
		std::thread([this, aliveToken, type, onComplete]() {
			if (!aliveToken->load()) return;
			StopModel(type);
			if (aliveToken->load() && onComplete) {
				onComplete();
			}
		}).detach();
	}

	ServerStatusInfo ModelManager::GetHealthStatus(TargetModelType targetType) const {
		ServerStatusInfo info;
		info.activeType = targetType;

		auto now = std::chrono::steady_clock::now();
		{
			std::lock_guard<std::mutex> lock(m_healthCacheMutex);
			auto it = m_healthCache.find(static_cast<int>(targetType));
			if (it != m_healthCache.end()) {
				auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - it->second.timestamp).count();
				if (elapsedMs < 1200) {
					return it->second.info;
				}
			}
		}

		auto appConfig = m_configManager ? m_configManager->GetConfig() : AppConfig{};

		if (targetType == TargetModelType::Translation) {
			info.currentModel = appConfig.modelPath;
			if (appConfig.modelPath.empty() || !FileExists(appConfig.modelPath)) {
				info.state = ServerHealthState::Unconfigured;
				info.message = TR_STD("core.model.trans_unconfigured");
			} else if (m_isTransSwitching.load(std::memory_order_acquire)) {
				info.state = ServerHealthState::Loading;
				info.message = TR_STD("core.model.trans_loading");
			} else if (m_transServer) {
				m_transServer->QueryHealth(info);
				info.activeType = targetType;
				info.currentModel = appConfig.modelPath;
				info.port = m_transServer->GetPort();
				info.baseUrl = m_transServer->GetBaseUrl();
			}
		}
		else if (targetType == TargetModelType::Ocr) {
			info.currentModel = appConfig.ocrModelPath;
			if (appConfig.ocrModelPath.empty() || !FileExists(appConfig.ocrModelPath) ||
				appConfig.ocrMmprojPath.empty() || !FileExists(appConfig.ocrMmprojPath)) {
				info.state = ServerHealthState::Unconfigured;
				info.message = TR_STD("core.model.ocr_unconfigured");
			} else if (m_isOcrSwitching.load(std::memory_order_acquire)) {
				info.state = ServerHealthState::Loading;
				info.message = TR_STD("core.model.ocr_loading");
			} else if (m_ocrServer) {
				m_ocrServer->QueryHealth(info);
				info.activeType = targetType;
				info.currentModel = appConfig.ocrModelPath;
				info.port = m_ocrServer->GetPort();
				info.baseUrl = m_ocrServer->GetBaseUrl();
			}
		}
		else if (targetType == TargetModelType::DocLayout) {
			std::string resolvedPath = DocLayoutEngine::ResolveLayoutModelPath(appConfig.layoutModelPath);
			info.currentModel = resolvedPath.empty() ? appConfig.layoutModelPath : resolvedPath;
			if (m_layoutEngine && m_layoutEngine->IsLoaded()) {
				info.state = ServerHealthState::Ready;
				info.message = TR_STD("core.model.layout_ready");
			} else if (resolvedPath.empty()) {
				info.state = ServerHealthState::Unconfigured;
				info.message = TR_STD("core.model.layout_unconfigured");
			} else {
				info.state = ServerHealthState::Offline;
				info.message = TR_STD("core.model.layout_not_ready");
			}
		}
		else if (targetType == TargetModelType::Asr) {
			std::string resolveErr;
			std::string resolvedPath = ResolveConfiguredAsrPath(appConfig, resolveErr);
			const std::string& rawConfiguredPath = (appConfig.asrEngineType == 1)
				? appConfig.cohereAsrModelPath : appConfig.asrModelPath;
			info.currentModel = resolvedPath.empty() ? rawConfiguredPath : resolvedPath;
			auto curAsr = GetAsrEngine();
			bool engineMatches = (m_activeAsrEngineType == appConfig.asrEngineType);
			const char* asrName = ModelPresets::ActiveAsrShortName(appConfig.asrEngineType);
			if (m_isAsrSwitching.load(std::memory_order_acquire)) {
				info.state = ServerHealthState::Loading;
				info.message = TR_FMT_STD("core.model.asr_loading", asrName);
			} else if (engineMatches && curAsr && curAsr->IsLoaded()) {
				info.state = ServerHealthState::Ready;
				info.message = TR_FMT_STD("core.model.asr_ready", asrName);
			} else if (resolvedPath.empty()) {
				info.state = ServerHealthState::Unconfigured;
				info.message = resolveErr.empty() ? TR_STD("core.model.asr_unconfigured") : resolveErr;
			} else {
				info.state = ServerHealthState::Offline;
				info.message = TR_STD("core.model.asr_not_ready");
			}
		}
		else {
			info.state = ServerHealthState::Offline;
			info.message = TR_STD("core.model.unspecified");
		}

		{
			std::lock_guard<std::mutex> lock(m_healthCacheMutex);
			m_healthCache[static_cast<int>(targetType)] = { info, now };
		}

		return info;
	}

	void ModelManager::ExecuteTranslationStream(
		const TranslationTask& task,
		StreamTokenCallback onToken,
		StreamCompleteCallback onComplete,
		std::shared_ptr<std::atomic<bool>> taskCancelToken) {

		if (!m_transClient) {
			if (onComplete) onComplete(false, "", TR_STD("core.model.trans_client_not_ready"));
			return;
		}

		if (task.GetSourceText().empty()) {
			if (onComplete) onComplete(true, "", "");
			return;
		}

		m_transClient->TranslateStreamAsync(task, onToken, [this, task, onComplete](bool success, const std::string& fullText, const std::string& error) {
			if (success && !fullText.empty()) {
				HistoryRecord record;
				record.sourceText = task.GetSourceText();
				record.translatedText = fullText;
				record.sourceLang = task.GetSourceLanguage();
				record.targetLang = task.GetTargetLanguage();
				record.timestamp = std::chrono::system_clock::now();
				AddHistory(record);
			}

			if (onComplete) {
				onComplete(success, fullText, error);
			}
		}, taskCancelToken);
	}

	void ModelManager::ExecuteOcrStream(
		const std::string& imagePath,
		const std::string& taskType,
		OcrTokenCallback onToken,
		OcrCompleteCallback onComplete,
		std::shared_ptr<std::atomic<bool>> taskCancelToken) {

		if (m_ocrClient) {
			m_ocrClient->RecognizeStream(imagePath, taskType, "", "", onToken, onComplete, taskCancelToken);
		}
		else if (onComplete) {
			onComplete("", false, TR_STD("core.model.ocr_client_not_ready"));
		}
	}

	void ModelManager::CancelInference(TargetModelType type) {
		if (type == TargetModelType::Translation || type == TargetModelType::None) {
			if (m_transClient) {
				m_transClient->CancelCurrentTask();
			}
		}
		if (type == TargetModelType::Ocr || type == TargetModelType::None) {
			if (m_ocrClient) {
				m_ocrClient->CancelCurrentTask();
			}
		}
	}

	void ModelManager::ResetCancelState(TargetModelType type) {
		if (type == TargetModelType::Translation || type == TargetModelType::None) {
			if (m_transClient) {
				m_transClient->ResetCancelState();
			}
		}
		if (type == TargetModelType::Ocr || type == TargetModelType::None) {
			if (m_ocrClient) {
				m_ocrClient->ResetCancelState();
			}
		}
	}

	void ModelManager::AddHistory(const HistoryRecord& record) {
		std::lock_guard<std::mutex> lock(m_historyMutex);
		m_history.push_back(record);
	}

	std::vector<HistoryRecord> ModelManager::GetHistory() const {
		std::lock_guard<std::mutex> lock(m_historyMutex);
		return m_history;
	}

	void ModelManager::ClearHistory() {
		std::lock_guard<std::mutex> lock(m_historyMutex);
		m_history.clear();
	}

} // namespace LinguaAlpaca

