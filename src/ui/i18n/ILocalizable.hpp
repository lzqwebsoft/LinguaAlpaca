#pragma once
#pragma execution_character_set("utf-8")

namespace LinguaAlpaca::UI {

/// 多语言响应接口：自定义复合控件与视图继承此接口即可参与语言树的自动递归热更新
class ILocalizable {
public:
    virtual ~ILocalizable() = default;
    virtual void ApplyLanguage() = 0;
};

} // namespace LinguaAlpaca::UI
