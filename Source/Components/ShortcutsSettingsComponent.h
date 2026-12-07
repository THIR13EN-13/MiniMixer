#pragma once

#include <JuceHeader.h>
#include "KeyCaptureButton.h"
#include "../Settings/KeyboardShortcut.h"

namespace minimixer
{

//==============================================================================
/** 快捷键设置对话框的内容组件。

    包含两部分：
    - Global shortcuts：可配置现有全局动作（呼出窗口、全局旁通等）
    - Slot shortcuts：各插件槽的独立 bypass 快捷键，可设置默认旁通与触发模式
*/
class ShortcutsSettingsComponent  : public juce::Component,
                                    public KeyCaptureButton::Listener,
                                    public juce::Button::Listener,
                                    public juce::ComboBox::Listener
{
public:
    //==============================================================================
    class Listener
    {
    public:
        virtual ~Listener() = default;

        /** 用户点击 Apply/OK 后调用。 */
        virtual void shortcutsSettingsApplied() = 0;

        /** 用户点击 Cancel 或关闭窗口后调用。 */
        virtual void shortcutsSettingsCancelled() = 0;
    };

    //==============================================================================
    ShortcutsSettingsComponent();
    ~ShortcutsSettingsComponent() override = default;

    //==============================================================================
    void paint (juce::Graphics& g) override;
    void resized() override;
    void parentSizeChanged() override;
    void visibilityChanged() override;

    //==============================================================================
    void addListener (Listener* listener)     { listeners.add (listener); }
    void removeListener (Listener* listener)  { listeners.remove (listener); }

    //==============================================================================
    // KeyCaptureButton::Listener
    void inputSourceCaptureChanged (KeyCaptureButton* button, const ShortcutInputSource& newSource) override;

    //==============================================================================
    // juce::Button::Listener
    void buttonClicked (juce::Button* button) override;

    //==============================================================================
    // juce::ComboBox::Listener
    void comboBoxChanged (juce::ComboBox* comboBox) override;

    /** 丢弃当前编辑并恢复到打开时的设置。 */
    void cancelSettings();

private:
    //==============================================================================
    void setupSectionLabel (juce::Label& label, const juce::String& text);
    void setupLabel (juce::Label& label, const juce::String& text);
    void setupToggleButton (juce::ToggleButton& button, const juce::String& text);
    void setupKeyCaptureButton (KeyCaptureButton& button);
    void setupClearButton (juce::TextButton& button);
    void setupModeComboBox (juce::ComboBox& comboBox);
    void setupMidiDeviceComboBox (juce::ComboBox& comboBox);
    void refreshMidiDeviceList();
    void applyMidiDeviceSelection();

    void loadSettings();
    void applySettings();
    void resetToDefaults();

    /** 根据当前实际轨道刷新“轨道”下拉框，并保留原选择。 */
    void refreshTrackList();
    int getSelectedTrackIndex() const;
    void loadSlotRowsForSelectedTrack();

    /** 用当前轨道各槽位的插件名刷新槽位标签。 */
    void updateSlotLabels();

    void updateSlotShortcutFromUI (int trackIndex, int slotIndex);
    void updateUIFromSlotShortcut (int trackIndex, int slotIndex);
    void updateMuteShortcutFromUI();
    void updateMuteUIFromSelectedTrack();
    void updateRowVisibilityForSelectedTrack();

    //==============================================================================
    juce::Label midiDeviceSectionLabel;
    juce::Label midiDeviceDescriptionLabel;
    juce::ComboBox midiDeviceComboBox;

    //==============================================================================
    juce::Label globalSectionLabel;
    juce::Label globalDescriptionLabel;

    struct GlobalShortcutRow
    {
        juce::Label nameLabel;
        KeyCaptureButton captureButton;
        juce::Label descLabel;
    };

    std::array<GlobalShortcutRow, static_cast<size_t> (GlobalShortcutAction::numActions)> globalRows;

    //==============================================================================
    juce::Label slotSectionLabel;
    juce::Label slotDescriptionLabel;

    // 轨道选择：槽位快捷键按轨道分别配置
    juce::Label trackSectionLabel;
    juce::Label trackDescriptionLabel;
    juce::ComboBox trackComboBox;

    // 当前轨道的静音快捷键
    juce::Label muteLabel;
    KeyCaptureButton muteCaptureButton;
    juce::TextButton muteClearButton { TRANS("清除") };

    struct SlotShortcutRow
    {
        juce::Label slotLabel;
        KeyCaptureButton captureButton;
        juce::TextButton clearButton { TRANS("清除") };
        juce::ToggleButton defaultBypassToggle { TRANS("默认旁通") };
        juce::ComboBox modeComboBox;
    };

    std::array<SlotShortcutRow, maxNumPluginSlots> slotRows;

    //==============================================================================

public:
    // 供设置窗口底部固定按钮（重置为默认值 / 应用）调用
    void applyAllChanges() { applyMidiDeviceSelection(); applySettings(); }
    void resetAllToDefaults() { resetToDefaults(); }

private:

    ShortcutSettings workingSettings;
    bool updatingUI = false;

    juce::ListenerList<Listener> listeners;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ShortcutsSettingsComponent)
};

} // namespace minimixer
