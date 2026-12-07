#pragma once

#include <JuceHeader.h>
#include "../Settings/AppSettings.h"

namespace minimixer
{

//==============================================================================
/** 预设工具栏组件。

    显示当前 preset 名称，并提供 Save / Load / Delete / Settings 入口。
    具体状态序列化由 Listener 实现。
*/
class PresetBarComponent  : public juce::Component,
                            public juce::Button::Listener
{
public:
    //==============================================================================
    class Listener
    {
    public:
        virtual ~Listener() = default;

        /** 用户通过文件保存对话框选定目标文件后触发。 */
        virtual void savePresetRequested (const juce::File& presetFile) = 0;

        /** 用户通过文件打开对话框选定源文件后触发。 */
        virtual void loadPresetRequested (const juce::File& presetFile) = 0;

        /** 删除当前 preset 文件。 */
        virtual void deletePresetRequested (const juce::File& presetFile) = 0;

        virtual void settingsRequested() = 0;
    };

    //==============================================================================
    PresetBarComponent();
    ~PresetBarComponent() override = default;

    //==============================================================================
    /** 外部确认框处理器：标题、消息、确认按钮文字、确认回调。
        设置后用于替代原生 AlertWindow 显示覆盖在主窗口上的确认面板。 */
    using ConfirmHandler = std::function<void (const juce::String& title,
                                               const juce::String& message,
                                               const juce::String& confirmText,
                                               std::function<void()> onConfirm)>;
    void setConfirmHandler (ConfirmHandler handler);

    //==============================================================================
    void addListener (Listener* listener) { listeners.add (listener); }
    void removeListener (Listener* listener) { listeners.remove (listener); }

    //==============================================================================
    /** 设置当前 preset 名称与来源文件。 */
    void setCurrentPresetName (const juce::String& presetName,
                               const juce::File& sourceFile = {});

    /** 清空当前 preset 显示。 */
    void clearCurrentPreset();

    /** 当前 preset 名称。 */
    juce::String getCurrentPresetName() const
    {
        return currentPresetName;
    }

    //==============================================================================
    // 供外部（主菜单）触发这些操作
    void saveCurrentPreset();
    void savePreset();
    void loadPreset();
    void deletePreset();
    void openSettings();

    //==============================================================================
    void paint (juce::Graphics& g) override;
    void resized() override;
    void buttonClicked (juce::Button* button) override;

private:
    //==============================================================================
    void launchSavePresetDialog();
    void launchLoadPresetDialog();
    void updatePresetNameLabel();

    /** 返回文件选择器应使用的起始目录：优先上一次目录，失效则回退默认目录。 */
    juce::File getInitialPresetDirectory() const;

    //==============================================================================
    juce::Label presetNameLabel { {}, TRANS("--") };
    juce::TextButton saveButton { TRANS("保存") };
    juce::TextButton loadButton { TRANS("加载") };
    juce::TextButton deleteButton { TRANS("删除") };
    juce::TextButton settingsButton { TRANS("设置") };

    juce::String currentPresetName;
    juce::File currentPresetFile;
    mutable juce::File lastPresetDirectory;

    juce::ListenerList<Listener> listeners;
    ConfirmHandler confirmHandler;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PresetBarComponent)
};

} // namespace minimixer
