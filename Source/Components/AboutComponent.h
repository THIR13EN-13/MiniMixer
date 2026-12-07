#pragma once

#include <JuceHeader.h>

namespace minimixer
{

//==============================================================================
/** 关于页面组件。

    展示软件信息、开源协议、GitHub 地址以及第三方 SDK（ASIO、VST3、JUCE）的许可声明。
*/
class AboutComponent  : public juce::Component
{
public:
    //==============================================================================
    AboutComponent();
    ~AboutComponent() override = default;

    //==============================================================================
    void resized() override;

    //==============================================================================
    std::function<void()> onClose;

    /** 是否显示底部的 Close 按钮（内嵌到选项卡时通常隐藏）。 */
    void setCloseButtonVisible (bool shouldBeVisible);

private:
    //==============================================================================
    juce::Label titleLabel;
    juce::Label versionLabel;
    juce::TextEditor noticeEditor;
    juce::TextButton closeButton { TRANS("Close") };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AboutComponent)
};

} // namespace minimixer
