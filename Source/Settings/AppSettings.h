#pragma once

#include <JuceHeader.h>
#include <memory>
#include <vector>
#include "KeyboardShortcut.h"
#include "MidiShortcutInputManager.h"
#include "HidShortcutInputManager.h"

namespace minimixer
{

//==============================================================================
/** 管理 Minixer 的应用级偏好设置。

    负责持久化以下配置：
    - 开机自启（Windows 下写入当前用户注册表 Run 项）
    - 最小化启动
    - 启动时自动加载指定预设

    使用 JUCE 的 ApplicationProperties / PropertiesFile 将设置保存到用户目录。
    通过单例模式在 MainWindow、MainComponent、SettingsComponent 之间共享。
*/
class AppSettings  : public juce::DeletedAtShutdown,
                     public juce::ChangeBroadcaster
{
public:
    //==============================================================================
    static AppSettings& getInstance();

    //==============================================================================
    /** 强制保存当前设置到磁盘。 */
    void save();

    //==============================================================================
    bool getLaunchOnStartup() const noexcept          { return launchOnStartup; }
    void setLaunchOnStartup (bool shouldLaunch);

    bool getStartMinimized() const noexcept           { return startMinimized; }
    void setStartMinimized (bool shouldStartMinimized);

    bool getMinimizeToTray() const noexcept           { return minimizeToTray; }
    void setMinimizeToTray (bool shouldMinimizeToTray);

    bool getAutoLoadPreset() const noexcept           { return autoLoadPreset; }
    void setAutoLoadPreset (bool shouldAutoLoad);

    /** 旁路时是否保存状态并销毁插件实例，取消旁路时重新创建并恢复状态。
        默认 false。 */
    bool getSuspendPluginsOnBypass() const noexcept   { return suspendPluginsOnBypass; }
    void setSuspendPluginsOnBypass (bool shouldSuspend);

    /** 是否在独立宿主进程中加载 VST3 插件（沙箱）。默认 false。
        修改后仅对之后加载的插件生效，已加载的插件不受影响。 */
    bool getSandboxPlugins() const noexcept           { return sandboxPlugins; }
    void setSandboxPlugins (bool shouldUseSandbox);

    /** 是否隐藏轨道顶部的输入/输出选择。默认 false。 */
    bool getHideTrackRouting() const noexcept         { return hideTrackRouting; }
    void setHideTrackRouting (bool shouldHide);

    /** 是否隐藏插件槽/发送区滚动条并取消其预留宽度。默认 false。 */
    bool getHideRackScrollbars() const noexcept       { return hideRackScrollbars; }
    void setHideRackScrollbars (bool shouldHide);

    /** 推子、旋钮和音量条的统一拖动精度档位（2=标准）。 */
    int getControlAdjustmentPrecision() const noexcept { return controlAdjustmentPrecision; }
    void setControlAdjustmentPrecision (int precision);
    double getControlDragSensitivity() const noexcept;

    /** 推子顶端对应的最大增益，仅允许 0、6、12 dB。 */
    int getFaderMaximumDb() const noexcept { return faderMaximumDb; }
    void setFaderMaximumDb (int maximumDb);

    /** 界面整体色调：色相 0..1（环绕）、饱和度 0..1、明度倍率 0.5..1.5。
        默认 saturation=0、brightness=1，即原始中性灰。 */
    float getThemeHue() const noexcept        { return themeHue; }
    float getThemeSaturation() const noexcept { return themeSaturation; }
    float getThemeBrightness() const noexcept { return themeBrightness; }
    void setThemeTint (float hue, float saturation, float brightness);

    /** 设置页上次关闭时的选项卡索引，默认 1（音频）。 */
    int getLastSettingsTabIndex() const noexcept { return lastSettingsTabIndex; }
    void setLastSettingsTabIndex (int tabIndex);

    /** 返回启动时自动加载的 preset 文件路径（可能为空）。 */
    juce::File getAutoLoadPresetFile() const          { return juce::File (autoLoadPresetPath); }

    /** 设置启动时自动加载的 preset 文件路径。 */
    void setAutoLoadPresetFile (const juce::File& file);

    /** 上次加载/保存预设时所在的目录；未保存过时返回空文件。 */
    juce::File getLastPresetDirectory() const;

    /** 保存上次加载/保存预设时所在的目录。 */
    void setLastPresetDirectory (const juce::File& directory);

    /** 上次导入 Studio One 歌曲时所在的目录；未保存过时返回空文件。 */
    juce::File getLastStudioOneImportDirectory() const;

    /** 保存上次导入 Studio One 歌曲时所在的目录。 */
    void setLastStudioOneImportDirectory (const juce::File& directory);

    /** 返回输入电平表保存的计量标准索引（0=dBFS，默认）。 */
    int getInputMeterStandard() const noexcept        { return inputMeterStandard; }
    void setInputMeterStandard (int standard);

    /** 返回输出电平表保存的计量标准索引（0=dBFS，默认）。 */
    int getOutputMeterStandard() const noexcept       { return outputMeterStandard; }
    void setOutputMeterStandard (int standard);

    /** 返回插件选择对话框的搜索匹配字段索引。
        0=Name, 1=Manufacturer, 2=Category, 3=All。默认 0（仅匹配插件名）。 */
    int getPluginSelectorSearchMode() const noexcept  { return pluginSelectorSearchMode; }
    void setPluginSelectorSearchMode (int mode);

    /** 返回插件选择对话框的列宽数组。
        顺序为 [Name, Manufacturer, Category]，默认 {280, 180, 140}。 */
    juce::Array<int> getPluginSelectorColumnWidths() const;
    void setPluginSelectorColumnWidths (const juce::Array<int>& widths);

    /** 返回多轨布局的 XML 字符串（由 MainComponent 解析）；未保存时返回空。 */
    juce::String getTrackLayout() const;

    /** 保存多轨布局的 XML 字符串（由 MainComponent 生成）。 */
    void setTrackLayout (const juce::String& layoutXml);

    //==============================================================================
    /** 返回应用数据目录（%AppData%/Minixer），不存在时会自动创建。 */
    juce::File getAppDataDirectory() const;

    /** 返回插件扫描列表文件路径。 */
    juce::File getPluginListFile() const;

    /** 返回扫描崩溃黑名单（dead man's pedal）文件路径。 */
    juce::File getDeadMansPedalFile() const;

    /** 返回插件黑名单 JSON 文件路径。 */
    juce::File getPluginBlacklistFile() const;

    /** 返回预设文件保存目录。 */
    juce::File getPresetsDirectory() const;

    /** 返回指定名称的预设文件路径。 */
    juce::File getPresetFile (const juce::String& presetName) const;

    /** 返回音频设备状态文件路径。 */
    juce::File getAudioDeviceStateFile() const;

    /** 保存 AudioDeviceManager 状态 XML。 */
    void saveAudioDeviceState (const juce::XmlElement& stateXml) const;

    /** 加载 AudioDeviceManager 状态 XML；不存在时返回 nullptr。 */
    std::unique_ptr<juce::XmlElement> loadAudioDeviceState() const;

    /** 保存主窗口位置和尺寸。 */
    void saveMainWindowBounds (const juce::Rectangle<int>& bounds);

    /** 加载主窗口位置和尺寸；未保存时返回空矩形。 */
    juce::Rectangle<int> loadMainWindowBounds() const;

    /** 返回 JUCE PropertiesFile 指针，供 PluginListComponent 等使用。 */
    juce::PropertiesFile* getPropertiesFile() const;

    //==============================================================================
    /** 返回当前快捷键配置（可修改）。 */
    ShortcutSettings& getShortcutSettings() noexcept { return shortcutSettings; }
    const ShortcutSettings& getShortcutSettings() const noexcept { return shortcutSettings; }

    /** 保存快捷键配置到 PropertiesFile。 */
    void saveShortcutSettings();

    /** 从 PropertiesFile 加载快捷键配置。 */
    void loadShortcutSettings();

    //==============================================================================
    /** 返回 MIDI 快捷键输入管理器。 */
    MidiShortcutInputManager& getMidiShortcutInputManager() noexcept { return *midiShortcutInputManager; }

    /** 返回 HID 快捷键输入管理器。 */
    HidShortcutInputManager& getHidShortcutInputManager() noexcept { return *hidShortcutInputManager; }

    /** 当前用于快捷键的 MIDI 输入设备名称。 */
    juce::String getMidiShortcutDeviceName() const noexcept { return midiShortcutDeviceName; }
    void setMidiShortcutDeviceName (const juce::String& name);

    //==============================================================================
    /** 是否首次启动（首次启动时弹出音频设备设置页）。 */
    bool isFirstLaunch() const noexcept { return firstLaunch; }
    void markFirstLaunchCompleted();

    /** 当前轨道名称缓存（由 MainComponent 维护，供快捷键设置页按轨道展示）。 */    const juce::StringArray& getCurrentTrackNames() const noexcept { return currentTrackNames; }
    void setCurrentTrackNames (const juce::StringArray& names) { currentTrackNames = names; }

    /** 当前各轨道插件槽的显示名称缓存（按轨道索引，供快捷键设置页显示插件名）。 */
    const juce::StringArray& getCurrentSlotPluginNames (int trackIndex) const noexcept
    {
        static const juce::StringArray empty;

        if (trackIndex < 0 || trackIndex >= static_cast<int> (currentSlotPluginNames.size()))
            return empty;

        return currentSlotPluginNames[static_cast<size_t> (trackIndex)];
    }

    void setCurrentSlotPluginNames (const std::vector<juce::StringArray>& names)
    {
        currentSlotPluginNames = names;
    }

private:
    //==============================================================================
    AppSettings();
    ~AppSettings() override;

    void applyLaunchOnStartup();

    //==============================================================================
    std::unique_ptr<juce::ApplicationProperties> props;

    bool launchOnStartup = false;
    bool firstLaunch = true;
    bool startMinimized = false;
    bool minimizeToTray = true;
    bool autoLoadPreset = false;
    bool suspendPluginsOnBypass = false;
    bool sandboxPlugins = false;
    bool hideTrackRouting = false;
    bool hideRackScrollbars = false;
    int controlAdjustmentPrecision = 2;
    int faderMaximumDb = 12;
    float themeHue = 0.0f;
    float themeSaturation = 0.0f;
    float themeBrightness = 1.0f;
    int lastSettingsTabIndex = 1;
    juce::String autoLoadPresetPath;
    juce::String lastPresetDirectoryPath;
    juce::String lastStudioOneImportDirectoryPath;
    int inputMeterStandard = 0;
    int outputMeterStandard = 0;
    int pluginSelectorSearchMode = 0;

    ShortcutSettings shortcutSettings;

    std::unique_ptr<MidiShortcutInputManager> midiShortcutInputManager;
    std::unique_ptr<HidShortcutInputManager>  hidShortcutInputManager;
    juce::String midiShortcutDeviceName;
    juce::StringArray currentTrackNames;
    std::vector<juce::StringArray> currentSlotPluginNames;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AppSettings)
};

} // namespace minimixer
