#pragma execution_character_set("utf-8")
#include "SplashScreen.hpp"
#include "core/I18n.hpp"
#include "../theme/IconManager.hpp"
#include "../theme/AppIcons.hpp"
#include "../theme/PlatformThemeHelper.hpp"

#include <wx/dcbuffer.h>
#include <wx/graphics.h>
#include <wx/filename.h>
#include <filesystem>
#include <thread>
#include <chrono>
#include <mutex>
#include <condition_variable>
#include <cmath>
#include <algorithm>

#ifdef _WIN32
#include <windows.h>
#endif

namespace LinguaAlpaca::UI {

	SplashScreen::SplashScreen(wxWindow* parent)
		: wxFrame(parent, wxID_ANY, "", wxDefaultPosition, dip(460, 212),
			wxFRAME_NO_TASKBAR | wxSTAY_ON_TOP | wxBORDER_NONE),
		m_animTimer(this),
		m_finishTimer(this),
		m_statusText(TR("splash.starting")) {

		SetClientSize(dip(460, 212));
		SetMinClientSize(dip(460, 212));
		SetMaxClientSize(dip(460, 212));

		InitUI();
	}

	SplashScreen::~SplashScreen() {
		ThemeManager::GetInstance().UnregisterCallback(m_themeCallbackId);
		m_themeCallbackId = 0;
		if (m_animTimer.IsRunning()) {
			m_animTimer.Stop();
		}
		if (m_finishTimer.IsRunning()) {
			m_finishTimer.Stop();
		}
	}

	void SplashScreen::InitUI() {
		SetBackgroundStyle(wxBG_STYLE_PAINT);

		PlatformThemeHelper::ApplyWindowAppearance(this, ThemeManager::GetInstance().GetCurrentTheme());
		m_themeCallbackId = ThemeManager::GetInstance().RegisterCallback([this](ThemeMode mode) {
			PlatformThemeHelper::ApplyAppAppearance(mode);
			PlatformThemeHelper::ApplyWindowAppearance(this, mode);
			Refresh();
		});

		Bind(wxEVT_PAINT, &SplashScreen::OnPaint, this);

		// 绑定平滑插值动画定时器 (约 60fps, 16ms 间隔)
		Bind(wxEVT_TIMER, &SplashScreen::OnAnimTimer, this, m_animTimer.GetId());
		// 绑定完成后的延时切换定时器
		Bind(wxEVT_TIMER, &SplashScreen::OnFinishTimer, this, m_finishTimer.GetId());

		m_animTimer.Start(16);
	}

#ifdef __WXMSW__
	WXLRESULT SplashScreen::MSWWindowProc(WXUINT nMsg, WXWPARAM wParam, WXLPARAM lParam) {
		if (nMsg == WM_SETTINGCHANGE && lParam != 0) {
			const wchar_t* area = reinterpret_cast<const wchar_t*>(lParam);
			if (wcscmp(area, L"ImmersiveColorSet") == 0) {
				CallAfter([]() {
					ThemeManager::GetInstance().RefreshSystemTheme();
				});
			}
		}
		return wxFrame::MSWWindowProc(nMsg, wParam, lParam);
	}
#endif

	void SplashScreen::SetProgress(float targetProgress, const wxString& statusText) {
		m_targetProgress = std::clamp(targetProgress, 0.0f, 100.0f);
		if (!statusText.IsEmpty()) {
			m_statusText = statusText;
		}
		Refresh();
	}

	void SplashScreen::StartInitialization(
		std::shared_ptr<ModelManager> modelManager,
		std::function<void()> onComplete) {

		m_modelManager = std::move(modelManager);
		m_onComplete = std::move(onComplete);
		m_targetProgress = 10.0f;
		m_currentProgress = 0.0f;
		m_statusText = TR("splash.init_env");

		RunInitPipeline();
	}

	void SplashScreen::RunInitPipeline() {
		// 采用独立后台线程按序执行初始化流水线
		std::thread([this]() {
			// 阶段 1: 核心配置与基础运行环境加载 (10% -> 25%)
			auto updateProgress = BindUi([this](float progress, wxString status) {
				SetProgress(progress, status);
			});

			updateProgress(15.0f, TR("splash.loading_config"));
			std::this_thread::sleep_for(std::chrono::milliseconds(100));

			updateProgress(25.0f, TR("splash.config_loaded"));
			std::this_thread::sleep_for(std::chrono::milliseconds(80));

			// 阶段 2: 词典引擎与本地词典库解析 (25% -> 55%)
			updateProgress(35.0f, TR("splash.scanning_dicts"));
			if (m_modelManager) {
				auto dictEngine = m_modelManager->GetDictEngine();
				auto configMgr = m_modelManager->GetConfigManager();
				if (dictEngine && configMgr) {
					std::string dictDir = configMgr->GetConfig().dictDirPath;
					if (!dictDir.empty()) {
						updateProgress(42.0f, TR("splash.loading_dict_index"));
						dictEngine->LoadDictionaries(dictDir);

						auto dicts = dictEngine->GetLoadedDictionaries();
						size_t wordCount = dictEngine->GetTotalWordCount();
						if (!dicts.empty() && wordCount > 0) {
							wxString dictName = wxString::FromUTF8(dicts[0].bookName);
							if (dicts.size() > 1) {
								dictName += TR_FMT("splash.dict_more_suffix", dicts.size());
							}
							wxString msg = TR_FMT("splash.dict_loaded", dictName, wordCount);
							updateProgress(55.0f, msg);
						}
						else {
							updateProgress(55.0f, TR("splash.dict_ready_empty"));
						}
					}
					else {
						updateProgress(55.0f, TR("splash.dict_ready_unconfigured"));
					}
				}
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(120));

			// 阶段 3: 本地翻译大模型预热与健康状态校验 (55% -> 90%)
			updateProgress(60.0f, TR("splash.checking_trans_model"));

			if (m_modelManager) {
				auto configMgr = m_modelManager->GetConfigManager();
				std::string modelPath = configMgr ? configMgr->GetConfig().modelPath : "";

				if (!modelPath.empty() && wxFileExists(wxString::FromUTF8(modelPath))) {
					wxFileName fn(wxString::FromUTF8(modelPath));
					wxString modelName = fn.GetFullName();
					updateProgress(68.0f, TR_FMT("splash.starting_trans_model", modelName));

					std::mutex cvMtx;
					std::condition_variable cv;
					bool done = false;
					bool loadSuccess = false;
					std::string resultMsg;

					// 异步拉起翻译模型并等待直到确认就绪
					m_modelManager->EnsureModelAsync(
						TargetModelType::Translation,
						[updateProgress](const std::string& statusMsg) {
							updateProgress(80.0f, TR_FMT("splash.trans_engine_status", statusMsg));
						},
						[&cvMtx, &cv, &done, &loadSuccess, &resultMsg](bool success, const ServerStatusInfo& info) {
							std::lock_guard<std::mutex> lock(cvMtx);
							done = true;
							loadSuccess = success;
							resultMsg = info.message;
							cv.notify_one();
						}
					);

					// 严格等待模型加载完毕并完全确认正常运行
					std::unique_lock<std::mutex> lock(cvMtx);
					cv.wait(lock, [&done]() { return done; });

					if (loadSuccess) {
						updateProgress(90.0f, TR("splash.trans_ready"));
					}
					else {
						updateProgress(90.0f, TR_FMT("splash.trans_error", resultMsg));
					}
				}
				else {
					updateProgress(90.0f, TR("splash.trans_unconfigured"));
				}
			}

			std::this_thread::sleep_for(std::chrono::milliseconds(120));

			// 阶段 4: 初始化全局划词服务与悬浮组件 (90% -> 100%)
			updateProgress(95.0f, TR("splash.init_selection"));
			std::this_thread::sleep_for(std::chrono::milliseconds(80));

			auto finishProgress = BindUi([this]() {
				SetProgress(100.0f, TR("splash.all_ready"));
				m_pipelineFinished = true;
				});

			finishProgress();
			}).detach();
	}

	void SplashScreen::OnAnimTimer(wxTimerEvent& WXUNUSED(event)) {
		float diff = m_targetProgress - m_currentProgress;

		if (std::abs(diff) > 0.08f) {
			// 缓动平滑插值 Lerp
			m_currentProgress += diff * 0.16f;
			Refresh();
		}
		else {
			m_currentProgress = m_targetProgress;
			Refresh();
		}

		// 检查是否所有流水线完毕且进度已达到 100%
		if (m_pipelineFinished && m_currentProgress >= 99.5f && !m_callbackTriggered) {
			m_callbackTriggered = true;
			m_currentProgress = 100.0f;
			m_statusText = TR("splash.entering_app");
			Refresh();
			m_animTimer.Stop();

			// 停留 260ms 呈现完整的 100% 状态，然后平滑过渡
			m_finishTimer.StartOnce(260);
		}
	}

	void SplashScreen::OnFinishTimer(wxTimerEvent& WXUNUSED(event)) {
		if (m_onComplete) {
			auto cb = std::move(m_onComplete);
			m_onComplete = nullptr;
			cb();
		}
	}

	void SplashScreen::OnPaint(wxPaintEvent& WXUNUSED(event)) {
		wxAutoBufferedPaintDC dc(this);
		wxSize size = GetClientSize();
		if (size.x <= 0 || size.y <= 0) return;

		auto palette = ThemeColors::GetCurrentPalette();

		dc.SetBackground(wxBrush(palette.cardBg));
		dc.Clear();

		std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
		if (!gc) return;

		// 1. 绘制纯色背景与精细直角矩形边框
		gc->SetBrush(gc->CreateBrush(wxBrush(palette.cardBg)));
		gc->SetPen(gc->CreatePen(wxPen(palette.cardBorder, 1.0)));
		gc->DrawRectangle(0.5, 0.5, size.x - 1.0, size.y - 1.0);

		// 2. 第一行：精致 Logo (42x42) + 主标题与英文副标组合
		wxSize logoSize = dip(42, 42);
		wxBitmapBundle logoBundle = IconManager::GetAppLogoBundle(wxSize(42, 42));
		wxBitmap logoBmp = IconManager::GetBitmap(this, logoBundle, logoSize);

		wxFont titleFont = ThemeFont::GetFont(FontRole::SectionTitle);
		wxFont subTitleFont = ThemeFont::MakeFont(11, wxFONTWEIGHT_NORMAL);

		wxString titleCn = L"译灵驼";
		wxString titleEn = L"LinguaAlpaca";

		gc->SetFont(titleFont, palette.textPrimary);
		double twCn = 0, thCn = 0;
		gc->GetTextExtent(titleCn, &twCn, &thCn);

		gc->SetFont(subTitleFont, palette.textSecondary);
		double twEn = 0, thEn = 0;
		gc->GetTextExtent(titleEn, &twEn, &thEn);

		double dotW = 0, dotH = 0;
		wxString dotStr = L"·";
		gc->GetTextExtent(dotStr, &dotW, &dotH);

		double headerGap = 12_dip;
		double itemGap = 6_dip;
		double textTotalW = twCn + itemGap + dotW + itemGap + twEn;
		double totalHeaderW = logoSize.x + headerGap + textTotalW;
		double headerStartX = (size.x - totalHeaderW) / 2.0;
		double headerY = 18_dip;

		// 绘制 Logo
		if (logoBmp.IsOk()) {
			gc->DrawBitmap(logoBmp, headerStartX, headerY, logoSize.x, logoSize.y);
		}

		// 绘制文本 (中文加粗主标题 + 点分隔符 + 英文优雅副标)
		double textBaseX = headerStartX + logoSize.x + headerGap;
		double textCenterY = headerY + (logoSize.y / 2.0);

		gc->SetFont(titleFont, palette.textPrimary);
		gc->DrawText(titleCn, textBaseX, textCenterY - thCn / 2.0);

		gc->SetFont(subTitleFont, palette.textSecondary);
		gc->DrawText(dotStr, textBaseX + twCn + itemGap, textCenterY - dotH / 2.0);
		gc->DrawText(titleEn, textBaseX + twCn + itemGap + dotW + itemGap, textCenterY - thEn / 2.0);

		// 3. 第二行：左侧加载阶段状态描述，右侧百分比数字
		double marginX = 28_dip;
		double statusY = headerY + logoSize.y + 15_dip;

		// 百分比文字 (加粗高亮主色，靠右固定排版)
		wxFont percentFont = ThemeFont::MakeFont(10, wxFONTWEIGHT_BOLD);
		gc->SetFont(percentFont, palette.accentPrimary);

		int progressPercent = (int)std::round(m_currentProgress);
		wxString percentStr = wxString::Format(L"%d%%", progressPercent);
		double pw = 0, ph = 0;
		gc->GetTextExtent(percentStr, &pw, &ph);
		gc->DrawText(percentStr, size.x - marginX - pw, statusY);

		// 状态文字 (自适应剩余可用宽度，超长时智能截断省略，绝对不与百分比重叠或溢出)
		wxFont statusFont = ThemeFont::GetFont(FontRole::Control);
		gc->SetFont(statusFont, palette.textSecondary);

		double maxStatusW = (size.x - marginX - pw - 12_dip) - marginX;
		wxString displayStatus = m_statusText;
		double stw = 0, sth = 0;
		gc->GetTextExtent(displayStatus, &stw, &sth);

		if (stw > maxStatusW && maxStatusW > 30_dip) {
			while (!displayStatus.IsEmpty() && stw > maxStatusW) {
				displayStatus.RemoveLast();
				gc->GetTextExtent(displayStatus + L"...", &stw, &sth);
			}
			displayStatus += L"...";
		}
		gc->DrawText(displayStatus, marginX, statusY + (ph - sth) / 2.0);

		// 4. 第三行：现代胶囊发光渐变进度条
		double barY = statusY + sth + 7_dip;
		double barH = 5_dip;
		double barW = size.x - marginX * 2;

		// 轨道底槽
		gc->SetBrush(gc->CreateBrush(wxBrush(palette.windowBg)));
		gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(palette.cardBorder).Width(0.8)));
		gc->DrawRoundedRectangle(marginX, barY, barW, barH, 2.5_dip);

		// 进度条发光渐变填充
		double fillW = barW * (m_currentProgress / 100.0);
		if (fillW > 2.0) {
			wxGraphicsGradientStops fillGrad;
			fillGrad.Add(palette.accentPrimary, 0.0f);
			fillGrad.Add(palette.cardBorderActive, 1.0f);
			wxGraphicsBrush fillBrush = gc->CreateLinearGradientBrush(marginX, barY, marginX + fillW, barY, fillGrad);

			gc->SetBrush(fillBrush);
			gc->SetPen(*wxTRANSPARENT_PEN);
			gc->DrawRoundedRectangle(marginX, barY, fillW, barH, 2.5_dip);
		}

		// 5. 第四行：提炼合一的 Slogan 口号（支持按词/按字符自动换行，每行独立居中完整展示）
		wxFont sloganFont = ThemeFont::GetFont(FontRole::Caption);
		gc->SetFont(sloganFont, palette.textSecondary);

		wxString sloganText = TR("splash.slogan");
		double maxSloganW = size.x - 48_dip;
		double singleW = 0, singleH = 0;
		gc->GetTextExtent(sloganText, &singleW, &singleH);

		std::vector<wxString> sloganLines;
		if (singleW <= maxSloganW || maxSloganW <= 20_dip) {
			sloganLines.push_back(sloganText);
		} else {
			// 优先按空格分词换行（英文等拉丁语系不断词）；单个超长词或无空格文本按字符切分
			wxString curLine;
			size_t i = 0;
			const size_t n = sloganText.Length();
			while (i < n) {
				// 跳过行首空白
				if (curLine.IsEmpty() && sloganText[i] == L' ') {
					++i;
					continue;
				}
				// 提取下一个 token（连续非空格片段，或单个 CJK 字符）
				size_t start = i;
				bool isSpace = (sloganText[i] == L' ');
				if (isSpace) {
					++i;
				} else if (sloganText[i] > 0x2E80) {
					++i;
				} else {
					while (i < n && sloganText[i] != L' ' && sloganText[i] <= 0x2E80) {
						++i;
					}
				}
				wxString token = sloganText.Mid(start, i - start);
				wxString candidate = curLine + token;
				double cw = 0, ch = 0;
				gc->GetTextExtent(candidate, &cw, &ch);
				if (cw <= maxSloganW || curLine.IsEmpty()) {
					curLine = candidate;
				} else {
					curLine.Trim(true);
					if (!curLine.IsEmpty()) {
						sloganLines.push_back(curLine);
					}
					curLine = token;
					curLine.Trim(false);
				}
			}
			curLine.Trim(true);
			if (!curLine.IsEmpty()) {
				sloganLines.push_back(curLine);
			}
		}

		double lineSpacing = 3_dip;
		double sloganY = barY + barH + (sloganLines.size() > 1 ? 10_dip : 14_dip);
		double curY = sloganY;
		for (const auto& line : sloganLines) {
			double lw = 0, lh = 0;
			gc->GetTextExtent(line, &lw, &lh);
			gc->DrawText(line, (size.x - lw) / 2.0, curY);
			curY += (lh > 0 ? lh : singleH) + lineSpacing;
		}
		double sloganBottomY = curY - lineSpacing;

		// 6. 第五行：三个功能微徽章 (视觉对比度更舒适，圆角更圆润)
		const std::vector<wxString> badges = {
			TR("splash.badge.llama"),
			TR("splash.badge.dict"),
			TR("splash.badge.ocr")
		};

		wxFont badgeFont = ThemeFont::GetFont(FontRole::Caption);
		gc->SetFont(badgeFont, palette.accentPrimary);

		double badgeH = 18_dip;
		double badgePadH = 8_dip;
		double badgeGap = 8_dip;

		double totalBadgesW = 0;
		std::vector<double> badgeWidths;
		for (const auto& bText : badges) {
			double bw = 0, bh = 0;
			gc->GetTextExtent(bText, &bw, &bh);
			double itemW = bw + badgePadH * 2;
			badgeWidths.push_back(itemW);
			totalBadgesW += itemW;
		}
		totalBadgesW += (badges.size() - 1) * badgeGap;

		double curBadgeX = (size.x - totalBadgesW) / 2.0;
		double curBadgeY = sloganBottomY + 10_dip;

		for (size_t i = 0; i < badges.size(); ++i) {
			double bw = badgeWidths[i];

			// 胶囊背景与精细边框
			gc->SetBrush(gc->CreateBrush(wxBrush(palette.windowBg)));
			gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(palette.cardBorder).Width(0.8)));
			gc->DrawRoundedRectangle(curBadgeX, curBadgeY, bw, badgeH, 4.0_dip);

			// 文字居中绘制
			double textW = 0, textH = 0;
			gc->GetTextExtent(badges[i], &textW, &textH);
			gc->DrawText(badges[i], curBadgeX + (bw - textW) / 2.0, curBadgeY + (badgeH - textH) / 2.0);

			curBadgeX += bw + badgeGap;
		}
	}

} // namespace LinguaAlpaca::UI
