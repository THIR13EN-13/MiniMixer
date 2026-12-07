#include "ShortcutsSettingsComponent.h"
#include "../LookAndFeel/MixerLookAndFeel.h"
#include "../Settings/AppSettings.h"

#include <algorithm>

namespace minimixer
{

namespace
{
// 紧凑布局参数（统一在此调整，resized() 与内容高度计算共用）
constexpr int kRowHeight  = 24;
constexpr int kRowGap     = 5;
constexpr int kSectionGap = 8;
constexpr int kMarginX    = 14;
constexpr int kMarginY    = 12;

int computePreferredContentHeight (int numVisibleSlotRows)
{
    const int row = kRowHeight + kRowGap;
    int h = kMarginY;

    h += 3 * row;                                    // MIDI 分组：标题/说明/下拉
    h += kSectionGap;
    h += 2 * row;                                    // 全局分组：标题/说明
    h += static_cast<int> (GlobalShortcutAction::numActions) * row;
    h += kSectionGap;
    h += 2 * row;                                    // 槽位分组：标题/说明
    h += row;                                        // 当前轨道
    h += row;                                        // 轨道说明
    h += (1 + numVisibleSlotRows) * row;             // 静音 + 已加载插件
    h += kMarginY;
    return h;
}
} // anonymous namespace

//==============================================================================
ShortcutsSettingsComponent::ShortcutsSettingsComponent()
{
    setSize (560, computePreferredContentHeight (0));

    workingSettings = AppSettings::getInstance().getShortcutSettings();

    setupSectionLabel (midiDeviceSectionLabel, TRANS ("MIDI 快捷键输入"));
    setupLabel (midiDeviceDescriptionLabel, TRANS ("选择 MIDI 输入设备，用其音符/CC 作为槽位快捷键。"));
    setupMidiDeviceComboBox (midiDeviceComboBox);
    midiDeviceComboBox.addListener (this);

    setupSectionLabel (globalSectionLabel, TRANS ("全局快捷键"));
    setupLabel (globalDescriptionLabel, TRANS ("这些快捷键在整个 MiniMixer 窗口中生效。"));

    for (size_t i = 0; i < globalRows.size(); ++i)
    {
        auto action = static_cast<GlobalShortcutAction> (i);
        auto& row = globalRows[i];

        setupLabel (row.nameLabel, ShortcutSettings::getGlobalShortcutActionName (action));
        setupKeyCaptureButton (row.captureButton);
        setupLabel (row.descLabel, ShortcutSettings::getGlobalShortcutActionDescription (action));
        row.descLabel.setFont (juce::Font (juce::FontOptions (14.0f)));
        row.descLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getMutedTextColour());
        row.captureButton.addListener (this);
    }

    setupSectionLabel (slotSectionLabel, TRANS ("槽位旁通快捷键"));
    setupLabel (slotDescriptionLabel, TRANS ("槽位快捷键按轨道分别配置：先选择轨道，再为已加载的插件设置旁通快捷键。"));

    setupLabel (trackSectionLabel, TRANS ("当前轨道"));
    trackSectionLabel.setFont (juce::Font (juce::FontOptions (14.0f)).boldened());
    setupLabel (trackDescriptionLabel, TRANS ("每一条轨道的已加载插件都有独立的槽位快捷键，轨道另有一个静音快捷键。"));
    trackComboBox.setLookAndFeel (&getLookAndFeel());
    addAndMakeVisible (trackComboBox);
    trackComboBox.addListener (this);

    setupLabel (muteLabel, TRANS ("静音"));
    setupKeyCaptureButton (muteCaptureButton);
    setupClearButton (muteClearButton);
    muteCaptureButton.addListener (this);
    muteClearButton.addListener (this);

    for (int i = 0; i < static_cast<int> (slotRows.size()); ++i)
    {
        auto& row = slotRows[static_cast<size_t> (i)];

        setupLabel (row.slotLabel, TRANS ("槽位 ") + juce::String (i + 1));
        setupKeyCaptureButton (row.captureButton);
        setupClearButton (row.clearButton);
        setupToggleButton (row.defaultBypassToggle, TRANS ("默认旁通"));
        setupModeComboBox (row.modeComboBox);

        row.captureButton.addListener (this);
        row.clearButton.addListener (this);
        row.defaultBypassToggle.addListener (this);
        row.modeComboBox.addListener (this);
    }

    loadSettings();
}

//==============================================================================
void ShortcutsSettingsComponent::paint (juce::Graphics& g)
{
    g.fillAll (MixerLookAndFeel::getBackgroundColour());
}

//==============================================================================
void ShortcutsSettingsComponent::parentSizeChanged()
{
    // Viewport 的内容容器宽度会随窗口可视区域变化，页面宽度跟随它铺满，
    // 避免右侧留白导致控件右边缘与窗口对不齐
    if (auto* parent = getParentComponent())
    {
        const auto targetWidth = juce::jmax (480, parent->getWidth());

        if (targetWidth != getWidth())
            setSize (targetWidth, getHeight());
    }
}

//==============================================================================
void ShortcutsSettingsComponent::resized()
{
    auto bounds = getLocalBounds().reduced (kMarginX, kMarginY);
    const auto gap = kRowGap;
    const auto rowHeight = kRowHeight;

    auto layoutRow = [&bounds, rowHeight, gap] (juce::Component& comp)
    {
        comp.setBounds (bounds.removeFromTop (rowHeight));
        bounds.removeFromTop (gap);
    };

    layoutRow (midiDeviceSectionLabel);
    layoutRow (midiDeviceDescriptionLabel);
    layoutRow (midiDeviceComboBox);

    bounds.removeFromTop (kSectionGap);
    layoutRow (globalSectionLabel);
    layoutRow (globalDescriptionLabel);

    const auto nameWidth = 150;
    const auto captureWidth = 160;

    for (auto& row : globalRows)
    {
        auto rowBounds = bounds.removeFromTop (rowHeight);
        row.nameLabel.setBounds (rowBounds.removeFromLeft (nameWidth));
        rowBounds.removeFromLeft (gap);
        row.captureButton.setBounds (rowBounds.removeFromLeft (captureWidth));
        rowBounds.removeFromLeft (gap);
        row.descLabel.setBounds (rowBounds);
        bounds.removeFromTop (gap);
    }

    bounds.removeFromTop (kSectionGap);
    layoutRow (slotSectionLabel);
    layoutRow (slotDescriptionLabel);

    // 轨道选择：限制宽度，避免下拉框横跨整个页面
    {
        auto rowBounds = bounds.removeFromTop (rowHeight);
        trackSectionLabel.setBounds (rowBounds.removeFromLeft (150));
        rowBounds.removeFromLeft (gap);
        trackComboBox.setBounds (rowBounds.removeFromLeft (220));
        bounds.removeFromTop (gap);
    }

    layoutRow (trackDescriptionLabel);

    const auto slotCaptureWidth = 170;
    const auto clearWidth = 56;
    const auto toggleWidth = 100;
    const auto minModeWidth = 100;

    // 槽位标签显示插件名，需要更宽；空间不足时自动收缩，保证模式下拉仍可用
    const auto slotLabelWidth = juce::jlimit (70, 170,
        bounds.getWidth() - (4 * gap + slotCaptureWidth + clearWidth + toggleWidth + minModeWidth));

    auto layoutMuteRow = [&bounds, rowHeight, gap, slotLabelWidth, slotCaptureWidth, clearWidth]
                         (juce::Label& label, KeyCaptureButton& capture, juce::TextButton& clear)
    {
        auto rowBounds = bounds.removeFromTop (rowHeight);
        label.setBounds (rowBounds.removeFromLeft (slotLabelWidth));
        rowBounds.removeFromLeft (gap);
        capture.setBounds (rowBounds.removeFromLeft (slotCaptureWidth));
        rowBounds.removeFromLeft (gap);
        clear.setBounds (rowBounds.removeFromLeft (clearWidth));
        bounds.removeFromTop (gap);
    };

    // 静音快捷键
    layoutMuteRow (muteLabel, muteCaptureButton, muteClearButton);

    for (auto& row : slotRows)
    {
        if (! row.slotLabel.isVisible())
            continue;

        auto rowBounds = bounds.removeFromTop (rowHeight);
        row.slotLabel.setBounds (rowBounds.removeFromLeft (slotLabelWidth));
        rowBounds.removeFromLeft (gap);
        row.captureButton.setBounds (rowBounds.removeFromLeft (slotCaptureWidth));
        rowBounds.removeFromLeft (gap);
        row.clearButton.setBounds (rowBounds.removeFromLeft (clearWidth));
        rowBounds.removeFromLeft (gap);
        row.defaultBypassToggle.setBounds (rowBounds.removeFromLeft (toggleWidth));
        rowBounds.removeFromLeft (gap);
        // 模式下拉占满剩余宽度，右边缘与上方各行、窗口内容边界对齐
        row.modeComboBox.setBounds (rowBounds);
        bounds.removeFromTop (gap);
    }

    // “重置为默认值 / 应用”按钮已移到设置窗口底部固定栏（SettingsComponent），
    // 不再随本页内容滚动，因此这里不再布局它们
}

//==============================================================================
void ShortcutsSettingsComponent::visibilityChanged()
{
    if (isVisible())
    {
        // 每次显示窗口时从 AppSettings 重新加载，确保 Cancel 后丢弃未应用更改
        workingSettings = AppSettings::getInstance().getShortcutSettings();
        loadSettings();
    }
}

//==============================================================================
void ShortcutsSettingsComponent::inputSourceCaptureChanged (KeyCaptureButton* button,
                                                             const ShortcutInputSource& /*newSource*/)
{
    if (updatingUI)
        return;

    for (size_t i = 0; i < globalRows.size(); ++i)
    {
        if (button == &globalRows[i].captureButton)
        {
            workingSettings.setGlobalShortcut (static_cast<GlobalShortcutAction> (i), button->getKeyPress());
            return;
        }
    }

    for (int i = 0; i < static_cast<int> (slotRows.size()); ++i)
    {
        if (button == &slotRows[static_cast<size_t> (i)].captureButton)
        {
            updateSlotShortcutFromUI (getSelectedTrackIndex(), i);
            return;
        }
    }

    if (button == &muteCaptureButton)
    {
        updateMuteShortcutFromUI();
        return;
    }
}

//==============================================================================
void ShortcutsSettingsComponent::buttonClicked (juce::Button* button)
{
    if (updatingUI)
        return;

    for (int i = 0; i < static_cast<int> (slotRows.size()); ++i)
    {
        if (button == &slotRows[static_cast<size_t> (i)].clearButton)
        {
            slotRows[static_cast<size_t> (i)].captureButton.setInputSource ({});
            updateSlotShortcutFromUI (getSelectedTrackIndex(), i);
            return;
        }
    }

    for (int i = 0; i < static_cast<int> (slotRows.size()); ++i)
    {
        if (button == &slotRows[static_cast<size_t> (i)].defaultBypassToggle)
        {
            updateSlotShortcutFromUI (getSelectedTrackIndex(), i);
            return;
        }
    }

    if (button == &muteClearButton)
    {
        muteCaptureButton.setInputSource ({});
        updateMuteShortcutFromUI();
        return;
    }
}

//==============================================================================
void ShortcutsSettingsComponent::comboBoxChanged (juce::ComboBox* comboBox)
{
    if (updatingUI)
        return;

    if (comboBox == &midiDeviceComboBox)
        return; // 直到 Apply 才生效

    if (comboBox == &trackComboBox)
    {
        loadSlotRowsForSelectedTrack();
        return;
    }

    for (int i = 0; i < static_cast<int> (slotRows.size()); ++i)
    {
        if (comboBox == &slotRows[static_cast<size_t> (i)].modeComboBox)
        {
            updateSlotShortcutFromUI (getSelectedTrackIndex(), i);
            return;
        }
    }
}

//==============================================================================
void ShortcutsSettingsComponent::cancelSettings()
{
    // 丢弃本地修改，恢复到 AppSettings 中的值
    workingSettings = AppSettings::getInstance().getShortcutSettings();
    loadSettings();

    listeners.call ([] (Listener& l) { l.shortcutsSettingsCancelled(); });
}

//==============================================================================
void ShortcutsSettingsComponent::setupSectionLabel (juce::Label& label, const juce::String& text)
{
    label.setText (text, juce::dontSendNotification);
    label.setFont (juce::Font (juce::FontOptions (14.0f)).boldened());
    label.setColour (juce::Label::textColourId, MixerLookAndFeel::getAccentColour());
    label.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (label);
}

//==============================================================================
void ShortcutsSettingsComponent::setupLabel (juce::Label& label, const juce::String& text)
{
    label.setText (text, juce::dontSendNotification);
    label.setFont (juce::Font (juce::FontOptions (14.0f)));
    label.setColour (juce::Label::textColourId, MixerLookAndFeel::getTextColour());
    label.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (label);
}

//==============================================================================
void ShortcutsSettingsComponent::setupToggleButton (juce::ToggleButton& button, const juce::String& text)
{
    button.setButtonText (text);
    button.setLookAndFeel (&getLookAndFeel());
    button.setColour (juce::ToggleButton::textColourId, MixerLookAndFeel::getTextColour());
    addAndMakeVisible (button);
}

//==============================================================================
void ShortcutsSettingsComponent::setupKeyCaptureButton (KeyCaptureButton& button)
{
    button.setLookAndFeel (&getLookAndFeel());
    button.setColour (juce::TextButton::buttonColourId, MixerLookAndFeel::getSurfaceColour());
    button.setColour (juce::TextButton::textColourOffId, MixerLookAndFeel::getTextColour());
    addAndMakeVisible (button);
}

//==============================================================================
void ShortcutsSettingsComponent::setupClearButton (juce::TextButton& button)
{
    button.setLookAndFeel (&getLookAndFeel());
    button.setColour (juce::TextButton::buttonColourId, MixerLookAndFeel::getSurfaceColour());
    button.setColour (juce::TextButton::textColourOffId, MixerLookAndFeel::getTextColour());
    addAndMakeVisible (button);
}

//==============================================================================
void ShortcutsSettingsComponent::setupModeComboBox (juce::ComboBox& comboBox)
{
    comboBox.setLookAndFeel (&getLookAndFeel());
    comboBox.addItem (TRANS ("循环切换"), 1);
    comboBox.addItem (TRANS ("按住切换"), 2);
    comboBox.setSelectedId (1, juce::dontSendNotification);
    addAndMakeVisible (comboBox);
}

//==============================================================================
void ShortcutsSettingsComponent::setupMidiDeviceComboBox (juce::ComboBox& comboBox)
{
    comboBox.setLookAndFeel (&getLookAndFeel());
    addAndMakeVisible (comboBox);
    refreshMidiDeviceList();
}

//==============================================================================
void ShortcutsSettingsComponent::refreshMidiDeviceList()
{
    auto& manager = AppSettings::getInstance().getMidiShortcutInputManager();
    auto devices  = manager.getAvailableDevices();
    auto current  = manager.getCurrentDeviceName();

    midiDeviceComboBox.clear (juce::dontSendNotification);
    midiDeviceComboBox.addItem (TRANS ("无（禁用 MIDI 快捷键）"), 1);

    int selectedId = current.isEmpty() ? 1 : 0;
    int id = 2;

    for (const auto& name : devices)
    {
        midiDeviceComboBox.addItem (name, id);

        if (name == current)
            selectedId = id;

        ++id;
    }

    midiDeviceComboBox.setSelectedId (selectedId > 0 ? selectedId : 1, juce::dontSendNotification);
}

//==============================================================================
void ShortcutsSettingsComponent::applyMidiDeviceSelection()
{
    auto selectedName = midiDeviceComboBox.getText();

    if (midiDeviceComboBox.getSelectedId() == 1)
        selectedName.clear();

    AppSettings::getInstance().setMidiShortcutDeviceName (selectedName);
}

//==============================================================================
void ShortcutsSettingsComponent::loadSettings()
{
    updatingUI = true;

    refreshMidiDeviceList();
    refreshTrackList();

    for (size_t i = 0; i < globalRows.size(); ++i)
        globalRows[i].captureButton.setKeyPress (workingSettings.getGlobalShortcut (static_cast<GlobalShortcutAction> (i)));

    loadSlotRowsForSelectedTrack();

    updatingUI = false;
}

//==============================================================================
void ShortcutsSettingsComponent::refreshTrackList()
{
    auto& settings = AppSettings::getInstance();
    const auto& names = settings.getCurrentTrackNames();
    const int previousId = trackComboBox.getSelectedId();

    trackComboBox.clear (juce::dontSendNotification);

    if (names.isEmpty())
    {
        trackComboBox.addItem (TRANS ("轨道 1"), 1);
    }
    else
    {
        for (int i = 0; i < names.size(); ++i)
            trackComboBox.addItem (names[i], i + 1);
    }

    const int count = juce::jmax (1, names.size());
    const int selectedId = juce::jlimit (1, count, previousId > 0 ? previousId : 1);
    trackComboBox.setSelectedId (selectedId, juce::dontSendNotification);
}

//==============================================================================
int ShortcutsSettingsComponent::getSelectedTrackIndex() const
{
    return juce::jmax (0, trackComboBox.getSelectedId() - 1);
}

//==============================================================================
void ShortcutsSettingsComponent::loadSlotRowsForSelectedTrack()
{
    const bool wasUpdating = updatingUI;
    updatingUI = true;

    const int trackIndex = getSelectedTrackIndex();

    for (int i = 0; i < static_cast<int> (slotRows.size()); ++i)
        updateUIFromSlotShortcut (trackIndex, i);

    updateMuteUIFromSelectedTrack();

    updateSlotLabels();
    updateRowVisibilityForSelectedTrack();

    const int numVisibleRows = static_cast<int> (std::count_if (slotRows.begin(), slotRows.end(),
                                                                [] (const SlotShortcutRow& row)
                                                                {
                                                                    return row.slotLabel.isVisible();
                                                                }));
    setSize (getWidth(), computePreferredContentHeight (numVisibleRows));
    resized();

    updatingUI = wasUpdating;
}

//==============================================================================
void ShortcutsSettingsComponent::updateSlotLabels()
{
    const auto& names = AppSettings::getInstance().getCurrentSlotPluginNames (getSelectedTrackIndex());

    for (int i = 0; i < static_cast<int> (slotRows.size()); ++i)
    {
        auto& row = slotRows[static_cast<size_t> (i)];
        const juce::String pluginName = i < names.size() ? names[i] : juce::String();
        const bool hasPlugin = pluginName.isNotEmpty();

        row.slotLabel.setText (hasPlugin ? pluginName : juce::String(),
                               juce::dontSendNotification);

        // 空槽位没有可旁通的插件，禁用该行的快捷键设置
        row.slotLabel.setEnabled (hasPlugin);
        row.captureButton.setEnabled (hasPlugin);
        row.clearButton.setEnabled (hasPlugin);
        row.defaultBypassToggle.setEnabled (hasPlugin);
        row.modeComboBox.setEnabled (hasPlugin);
    }
}

//==============================================================================
void ShortcutsSettingsComponent::updateRowVisibilityForSelectedTrack()
{
    for (auto& row : slotRows)
    {
        // 只为已加载插件保留行；空槽不占布局空间，真实槽位索引不变。
        const bool visible = row.slotLabel.getText().isNotEmpty();
        row.slotLabel.setVisible (visible);
        row.captureButton.setVisible (visible);
        row.clearButton.setVisible (visible);
        row.defaultBypassToggle.setVisible (visible);
        row.modeComboBox.setVisible (visible);
    }
}

//==============================================================================
void ShortcutsSettingsComponent::updateMuteShortcutFromUI()
{
    workingSettings.setTrackMuteShortcut (getSelectedTrackIndex(),
                                          muteCaptureButton.getInputSource());
}

//==============================================================================
void ShortcutsSettingsComponent::updateMuteUIFromSelectedTrack()
{
    muteCaptureButton.setInputSource (workingSettings.getTrackMuteShortcut (getSelectedTrackIndex()));
}

//==============================================================================
void ShortcutsSettingsComponent::applySettings()
{
    AppSettings::getInstance().getShortcutSettings() = workingSettings;
    AppSettings::getInstance().saveShortcutSettings();

    listeners.call ([] (Listener& l) { l.shortcutsSettingsApplied(); });
}

//==============================================================================
void ShortcutsSettingsComponent::resetToDefaults()
{
    workingSettings.resetToDefaults();
    loadSettings();
}

//==============================================================================
void ShortcutsSettingsComponent::updateSlotShortcutFromUI (int trackIndex, int slotIndex)
{
    if (! juce::isPositiveAndBelow (slotIndex, static_cast<int> (slotRows.size())))
        return;

    auto& row = slotRows[static_cast<size_t> (slotIndex)];
    SlotShortcut shortcut;

    shortcut.inputSource    = row.captureButton.getInputSource();
    shortcut.defaultBypassed = row.defaultBypassToggle.getToggleState();
    shortcut.mode            = row.modeComboBox.getSelectedId() == 2 ? SlotShortcutMode::holdToggle
                                                                     : SlotShortcutMode::cycleToggle;

    workingSettings.setSlotShortcut (trackIndex, slotIndex, shortcut);
}

//==============================================================================
void ShortcutsSettingsComponent::updateUIFromSlotShortcut (int trackIndex, int slotIndex)
{
    if (! juce::isPositiveAndBelow (slotIndex, static_cast<int> (slotRows.size())))
        return;

    auto& shortcut = workingSettings.getSlotShortcut (trackIndex, slotIndex);
    auto& row = slotRows[static_cast<size_t> (slotIndex)];

    row.captureButton.setInputSource (shortcut.inputSource);
    row.defaultBypassToggle.setToggleState (shortcut.defaultBypassed, juce::dontSendNotification);
    row.modeComboBox.setSelectedId (shortcut.mode == SlotShortcutMode::holdToggle ? 2 : 1,
                                    juce::dontSendNotification);
}

} // namespace minimixer
