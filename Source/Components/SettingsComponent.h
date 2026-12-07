#pragma once

#include <JuceHeader.h>
#include "../Settings/AppSettings.h"
#include "../Settings/VirtualAudioDriver.h"
#include "../Plugin/PluginManagerComponent.h"
#include "../Bluetooth/BluetoothAudioManager.h"
#include "ShortcutsSettingsComponent.h"
#include "AboutComponent.h"

namespace minimixer
{

class AsioVadProRouter;

//==============================================================================
/** 色相滑块：轨道绘制为彩虹渐变，便于直接看出可选色相。 */
class HueSlider  : public juce::Slider
{
public:
    HueSlider();
    void paint (juce::Graphics& g) override;
};

//==============================================================================
/** 设置面板组件。

    选项卡：音频 / 蓝牙音频 / 插件管理 / 快捷键 / 关于
*/
class SettingsComponent  : public juce::Component,
                           public juce::ComboBox::Listener,
                           public juce::Button::Listener,
                           public juce::ChangeListener,
                           public ShortcutsSettingsComponent::Listener,
                           public BluetoothAudioManager::Listener,
                           public juce::ListBoxModel,
                           private juce::Timer
{
public:
    //==============================================================================
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void audioSettingsChanged() = 0;
        virtual void preferencesChanged() = 0;
        virtual void shortcutsChanged() {}
    };

    //==============================================================================
    SettingsComponent (juce::AudioDeviceManager& deviceManager,
                      BluetoothAudioManager& bluetoothMgr,
                      AsioVadProRouter& asioVadProRouter);
    ~SettingsComponent() override;

    //==============================================================================
    void addListener (Listener* listener) { listeners.add (listener); }
    void removeListener (Listener* listener) { listeners.remove (listener); }

    //==============================================================================
    void resized() override;
    void comboBoxChanged (juce::ComboBox* comboBox) override;
    void buttonClicked (juce::Button* button) override;
    void changeListenerCallback (juce::ChangeBroadcaster* source) override;

    //==============================================================================
    void grabInitialFocus();

private:
    //==============================================================================
    // BluetoothAudioManager::Listener
    void bluetoothDevicesChanged() override;
    void bluetoothConnectionStateChanged (const juce::String& deviceId,
                                          BluetoothConnectionState newState) override;
    void bluetoothErrorOccurred (const juce::String& message) override;

    // ListBoxModel（蓝牙设备列表）
    int getNumRows() override;
    void paintListBoxItem (int rowNumber, juce::Graphics& g,
                           int width, int height, bool rowIsSelected) override;
    void listBoxItemClicked (int row, const juce::MouseEvent& e) override;

    //==============================================================================
    void setupComboBox (juce::ComboBox& comboBox);
    void setupLabel (juce::Label& label, const juce::String& text);
    void setupSectionLabel (juce::Label& label, const juce::String& text);
    void setupToggleButton (juce::ToggleButton& button, const juce::String& text);

    void refreshDriverList();
    void refreshDeviceLists();
    void refreshBufferSizeList();
    void applyAudioSetup();
    void applyAsioDeviceSelection();
    juce::String applyDeviceSetup (const juce::AudioDeviceManager::AudioDeviceSetup& setup);
    void openAsioControlPanel();
    void updateUIFromSetup();
    void notifyAudioSettingsChanged();
    void notifyPreferencesChanged();
    void notifyShortcutsChanged();
    void layoutAudioPage();
    void layoutPreferencesPage();

    // 虚拟音频驱动页面
    void refreshVirtualDriverStatus();
    void startVirtualDriverOperation (VirtualDriverOperation operation);

    // 蓝牙页面
    void setupBluetoothPage();
    void refreshBluetoothDeviceList();
    void updateBluetoothStatusLabel();

    //==============================================================================
    // ShortcutsSettingsComponent::Listener
    void shortcutsSettingsApplied() override;
    void shortcutsSettingsCancelled() override;

    juce::AudioDeviceManager& deviceManager;
    BluetoothAudioManager& bluetoothManager;
    AsioVadProRouter& asioVadProRouter;

    //==============================================================================
    juce::AudioIODeviceType* getCurrentDeviceType() const;
    int findDeviceIndex (const juce::String& deviceName) const;
    juce::String getDisplayNameForDevice (int index) const;

    // 音频设备
    juce::Label audioSectionLabel;
    juce::Label driverLabel;
    juce::ComboBox driverComboBox;

    juce::Label inputDeviceLabel;
    juce::ComboBox inputDeviceComboBox;

    juce::Label outputDeviceLabel;
    juce::ComboBox outputDeviceComboBox;

    juce::Label bufferSizeLabel;
    juce::ComboBox bufferSizeComboBox;
    juce::TextButton asioControlPanelButton { TRANS("ASIO 控制面板") };

    //==============================================================================
    bool isAsioMode() const;

    // 应用偏好
    juce::Label controlAdjustmentPrecisionLabel;
    juce::Slider controlAdjustmentPrecisionSlider;

    // 界面整体色调
    juce::Label themeHueLabel;
    HueSlider themeHueSlider;
    juce::Label themeSaturationLabel;
    juce::Slider themeSaturationSlider;
    juce::Label themeBrightnessLabel;
    juce::Slider themeBrightnessSlider;
    bool themeSavePending = false;
    void setupThemeSlider (juce::Slider& slider, double minValue, double maxValue,
                           double defaultValue);
    void applyThemeFromSliders();
    void flushThemeSettings();
    void timerCallback() override;

    juce::Label faderMaximumLabel;
    juce::ComboBox faderMaximumComboBox;
    juce::ToggleButton launchOnStartupToggle;
    juce::ToggleButton startMinimizedToggle;
    juce::ToggleButton minimizeToTrayToggle;
    juce::ToggleButton suspendPluginsOnBypassToggle;
    juce::ToggleButton sandboxPluginsToggle;
    juce::ToggleButton hideTrackRoutingToggle;
    juce::ToggleButton hideRackScrollbarsToggle;

    // 插件管理 / 快捷键 / 关于：作为选项卡内嵌
    std::unique_ptr<PluginManagerComponent> pluginManagerPage;
    juce::Viewport shortcutsViewport { TRANS("Shortcuts Viewport") };
    std::unique_ptr<ShortcutsSettingsComponent> shortcutsPage;

    // 快捷键选项卡页 = 滚动区 + 底部固定按钮栏（按钮不随内容滚动）
    class ShortcutsTabPage : public juce::Component
    {
    public:
        std::function<void()> onResize;
        void resized() override { if (onResize) onResize(); }
    };

    ShortcutsTabPage shortcutsTabPage;
    juce::Component shortcutsFooter;
    juce::TextButton shortcutsResetButton { TRANS("重置为默认值") };
    juce::TextButton shortcutsApplyButton { TRANS("应用") };
    void layoutShortcutsTab();
    std::unique_ptr<AboutComponent> aboutPage;

    // 蓝牙页面
    juce::Component bluetoothPage;
    juce::Label bluetoothTitleLabel;
    juce::Label bluetoothDescLabel;
    juce::TextButton bluetoothRefreshButton { TRANS("刷新设备列表") };
    juce::ListBox bluetoothDeviceList;
    juce::Label bluetoothStatusLabel;
    juce::TextButton bluetoothOpenSystemSettingsButton { TRANS("打开 Windows 蓝牙设置") };

    juce::TabbedComponent tabs { juce::TabbedButtonBar::TabsAtTop };
    juce::Component preferencesPage;
    juce::Component audioPage;

    juce::Component virtualDriverPage;
    juce::Label virtualDriverTitleLabel;
    juce::Label virtualDriverDescriptionLabel;
    juce::Label virtualDriverStatusLabel;
    juce::TextButton installVirtualDriverButton { TRANS ("安装虚拟驱动") };
    juce::TextButton uninstallVirtualDriverButton { TRANS ("卸载虚拟驱动") };
    bool virtualDriverOperationInProgress = false;

    juce::StringArray allDeviceNames;
    juce::Array<bool> deviceIsInput;
    juce::Array<bool> deviceIsOutput;

    bool updatingUI = false;

    juce::ListenerList<Listener> listeners;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SettingsComponent)
};

} // namespace minimixer
