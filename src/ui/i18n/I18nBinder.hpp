#pragma once
#pragma execution_character_set("utf-8")

#include "ILocalizable.hpp"
#include "core/I18n.hpp"
#include <wx/hyperlink.h>
#include <wx/textctrl.h>
#include <wx/weakref.h>
#include <wx/wx.h>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace LinguaAlpaca::UI {

/**
 * @brief 声明式多语言绑定器（与 ThemeBinder 设计同源）
 *
 * 在 InitUI() 创建控件旁声明其文本资源 Key，语言热切换时通过 Apply()
 * 统一完成判空、文案更新、子 ILocalizable 控件树递归刷新及弹性重排。
 */
class I18nBinder {
public:
    /// 绑定任意支持 SetLabel 的控件 (wxStaticText, wxButton, wxCheckBox, CustomButton, wxHyperlinkCtrl 等)
    template <typename T>
    void BindLabel(T* ctrl, std::string key) {
        if (!ctrl) return;
        wxWeakRef<T> ref(ctrl);
        m_bindings.push_back([ref, key = std::move(key)]() {
            if (T* target = ref.get()) {
                target->SetLabel(TR(key));
                target->Refresh();
            }
        });
    }

    /// 绑定控件 Tooltip
    void BindTooltip(wxWindow* ctrl, std::string key) {
        if (!ctrl) return;
        wxWeakRef<wxWindow> ref(ctrl);
        m_bindings.push_back([ref, key = std::move(key)]() {
            if (wxWindow* target = ref.get()) {
                target->SetToolTip(TR(key));
            }
        });
    }

    /// 绑定输入提示占位符 (适用于任何提供 SetHint(const wxString&) 的控件，如 wxTextCtrl / CustomInputBox)
    template <typename T>
    void BindHint(T* ctrl, std::string key) {
        if (!ctrl) return;
        wxWeakRef<T> ref(ctrl);
        m_bindings.push_back([ref, key = std::move(key)]() {
            if (T* target = ref.get()) {
                target->SetHint(TR(key));
                target->Refresh();
            }
        });
    }

    /// 绑定自定义刷新逻辑（如 CustomChoice 选项、LeftAlignedRadioBox、SegmentedBar、动态拼接文本等）
    template <typename T, typename Fn>
    void BindCustom(T* ctrl, Fn&& fn) {
        if (!ctrl) return;
        wxWeakRef<T> ref(ctrl);
        m_bindings.push_back([ref, fn = std::forward<Fn>(fn)]() {
            if (T* target = ref.get()) {
                fn(target);
            }
        });
    }

    /// 绑定无控件依赖的刷新回调（例如刷新状态栏、重新计算徽章文本等）
    void BindAction(std::function<void()> fn) {
        if (!fn) return;
        m_bindings.push_back(std::move(fn));
    }

    /// 执行全部绑定，并递归通知子 ILocalizable 控件树，最后触发布局重排
    void Apply(wxWindow* root = nullptr) const {
        for (const auto& fn : m_bindings) {
            if (fn) {
                fn();
            }
        }
        if (root) {
            UpdateChildrenRecursive(root);
            root->Layout();
            root->Refresh();
        }
    }

    void Clear() {
        m_bindings.clear();
    }

private:
    static void UpdateChildrenRecursive(wxWindow* parent) {
        if (!parent) return;
        for (wxWindow* child : parent->GetChildren()) {
            if (auto* localizable = dynamic_cast<ILocalizable*>(child)) {
                localizable->ApplyLanguage();
            } else {
                UpdateChildrenRecursive(child);
            }
        }
    }

    std::vector<std::function<void()>> m_bindings;
};

} // namespace LinguaAlpaca::UI
