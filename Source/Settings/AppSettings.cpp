#include "AppSettings.h"
#include <cmath>

namespace minimixer
{

//==============================================================================
AppSettings& AppSettings::getInstance()
{
    static AppSettings* instance = new AppSettings();
    return *instance;
}

//==============================================================================
AppSettings::AppSettings()
{
    juce::PropertiesFile::Options options;
    options.applicationName      = "MiniMixer";
    options.filenameSuffix       = "settings";
    options.folderName           = "MiniMixer";
    options.osxLibrarySubFolder  = "Application Support";
    options.commonToAllUsers     = false;
    options.ignoreCaseOfKeyNames = true;

    // 主程序使用 exe 同级 Data；VST3 使用独立用户目录，避免误写宿主程序目录。
    options.folderName = getAppDataDirectory().getFullPathName();

    props = std::make_unique<juce::ApplicationProperties>();
    props->setStorageParameters (options);

    if (auto* user = props->getUserSettings())
    {
        launchOnStartup    = user->getBoolValue   ("launchOnStartup",    false);
        firstLaunch        = ! user->getBoolValue ("hasLaunchedBefore",   false);
        startMinimized     = user->getBoolValue   ("startMinimized",     false);
        minimizeToTray     = user->getBoolValue   ("minimizeToTray",     true);
        autoLoadPreset     = user->getBoolValue   ("autoLoadPreset",     false);
        suspendPluginsOnBypass = user->getBoolValue ("suspendPluginsOnBypass", false);
        sandboxPlugins     = user->getBoolValue   ("sandboxPlugins",      false);
        hideTrackRouting   = user->getBoolValue   ("hideTrackRouting",    false);
        hideRackScrollbars = user->getBoolValue   ("hideRackScrollbars",  false);
        const auto precisionVersion = user->getIntValue ("controlAdjustmentPrecisionVersion", 1);
        controlAdjustmentPrecision = user->getIntValue ("controlAdjustmentPrecision",
                                                        precisionVersion >= 2 ? 2 : 1);

        // 旧版下拉框的标准档位于索引 1；五档滑块将标准档移到中位索引 2。
        if (precisionVersion < 2)
            ++controlAdjustmentPrecision;

        controlAdjustmentPrecision = juce::jlimit (0, 4, controlAdjustmentPrecision);
        faderMaximumDb = user->getIntValue ("faderMaximumDb", 12);
        lastSettingsTabIndex = user->getIntValue ("lastSettingsTabIndex", 1);

        themeHue = static_cast<float> (user->getDoubleValue ("themeHue", 0.0));
        themeSaturation = static_cast<float> (user->getDoubleValue ("themeSaturation", 0.0));
        themeBrightness = static_cast<float> (user->getDoubleValue ("themeBrightness", 1.0));
        themeHue = themeHue - std::floor (themeHue);
        themeSaturation = juce::jlimit (0.0f, 1.0f, themeSaturation);
        themeBrightness = juce::jlimit (0.5f, 1.5f, themeBrightness);

        if (faderMaximumDb != 0 && faderMaximumDb != 6 && faderMaximumDb != 12)
            faderMaximumDb = 12;

        autoLoadPresetPath = user->getValue       ("autoLoadPresetPath", juce::String());
        lastPresetDirectoryPath = user->getValue  ("lastPresetDirectory", juce::String());
        lastStudioOneImportDirectoryPath = user->getValue ("lastStudioOneImportDirectory",
                                                           juce::String());
        inputMeterStandard = user->getIntValue    ("inputMeterStandard", 0);
        outputMeterStandard= user->getIntValue    ("outputMeterStandard",0);
        pluginSelectorSearchMode = user->getIntValue ("pluginSelectorSearchMode", 0);

        // 兼容旧版只保存了 preset 名称的配置：将其视为默认 Presets 目录下的文件。
        if (autoLoadPresetPath.isNotEmpty() && ! juce::File::isAbsolutePath (autoLoadPresetPath))
            autoLoadPresetPath = getPresetFile (autoLoadPresetPath).getFullPathName();

        midiShortcutDeviceName = user->getValue (MidiShortcutInputManager::getSettingsKey(), juce::String());
    }

   #if ! MINIMIXER_STANDALONE_PLUGIN
    midiShortcutInputManager = std::make_unique<MidiShortcutInputManager>();
    hidShortcutInputManager  = std::make_unique<HidShortcutInputManager>();

    loadShortcutSettings();

    // 启动时同步一次注册表，确保外部修改后仍能保持一致
    applyLaunchOnStartup();

    // 尝试连接上次使用的 MIDI 快捷键输入设备
    midiShortcutInputManager->setDevice (midiShortcutDeviceName);

    // 启动 HID Raw Input 监听（Windows 平台）
    hidShortcutInputManager->start();
   #endif
}

//==============================================================================
AppSettings::~AppSettings()
{
    save();
}

//==============================================================================
void AppSettings::save()
{
    if (props != nullptr)
        props->saveIfNeeded();
}

//==============================================================================
void AppSettings::markFirstLaunchCompleted()
{
    firstLaunch = false;

    if (auto* user = props->getUserSettings())
        user->setValue ("hasLaunchedBefore", true);

    save();
}

//==============================================================================
void AppSettings::setLaunchOnStartup (bool shouldLaunch)
{
    if (launchOnStartup == shouldLaunch)
        return;

    launchOnStartup = shouldLaunch;

    if (auto* user = props->getUserSettings())
        user->setValue ("launchOnStartup", launchOnStartup);

    applyLaunchOnStartup();
    save();
}

//==============================================================================
void AppSettings::setStartMinimized (bool shouldStartMinimized)
{
    if (startMinimized == shouldStartMinimized)
        return;

    startMinimized = shouldStartMinimized;

    if (auto* user = props->getUserSettings())
        user->setValue ("startMinimized", startMinimized);

    save();
}

//==============================================================================
void AppSettings::setMinimizeToTray (bool shouldMinimizeToTray)
{
    if (minimizeToTray == shouldMinimizeToTray)
        return;

    minimizeToTray = shouldMinimizeToTray;

    if (auto* user = props->getUserSettings())
        user->setValue ("minimizeToTray", minimizeToTray);

    save();
}

//==============================================================================
void AppSettings::setAutoLoadPreset (bool shouldAutoLoad)
{
    if (autoLoadPreset == shouldAutoLoad)
        return;

    autoLoadPreset = shouldAutoLoad;

    if (auto* user = props->getUserSettings())
        user->setValue ("autoLoadPreset", autoLoadPreset);

    save();
}

//==============================================================================
void AppSettings::setSuspendPluginsOnBypass (bool shouldSuspend)
{
    if (suspendPluginsOnBypass == shouldSuspend)
        return;

    suspendPluginsOnBypass = shouldSuspend;

    if (auto* user = props->getUserSettings())
        user->setValue ("suspendPluginsOnBypass", suspendPluginsOnBypass);

    save();
}

//==============================================================================
void AppSettings::setSandboxPlugins (bool shouldUseSandbox)
{
    if (sandboxPlugins == shouldUseSandbox)
        return;

    sandboxPlugins = shouldUseSandbox;

    if (auto* user = props->getUserSettings())
        user->setValue ("sandboxPlugins", sandboxPlugins);

    save();
}

//==============================================================================
void AppSettings::setHideTrackRouting (bool shouldHide)
{
    if (hideTrackRouting == shouldHide)
        return;

    hideTrackRouting = shouldHide;

    if (auto* user = props->getUserSettings())
        user->setValue ("hideTrackRouting", hideTrackRouting);

    save();
}

//==============================================================================
void AppSettings::setHideRackScrollbars (bool shouldHide)
{
    if (hideRackScrollbars == shouldHide)
        return;

    hideRackScrollbars = shouldHide;

    if (auto* user = props->getUserSettings())
        user->setValue ("hideRackScrollbars", hideRackScrollbars);

    save();
}

//==============================================================================
void AppSettings::setControlAdjustmentPrecision (int precision)
{
    precision = juce::jlimit (0, 4, precision);

    if (controlAdjustmentPrecision == precision)
        return;

    controlAdjustmentPrecision = precision;

    if (auto* user = props->getUserSettings())
    {
        user->setValue ("controlAdjustmentPrecision", controlAdjustmentPrecision);
        user->setValue ("controlAdjustmentPrecisionVersion", 2);
    }

    save();
}

double AppSettings::getControlDragSensitivity() const noexcept
{
    static constexpr double sensitivities[] { 4.0, 2.0, 1.0, 0.5, 0.25 };
    return sensitivities[juce::jlimit (0, 4, controlAdjustmentPrecision)];
}

//==============================================================================
void AppSettings::setFaderMaximumDb (int maximumDb)
{
    if (maximumDb != 0 && maximumDb != 6 && maximumDb != 12)
        maximumDb = 12;

    if (faderMaximumDb == maximumDb)
        return;

    faderMaximumDb = maximumDb;

    if (auto* user = props->getUserSettings())
        user->setValue ("faderMaximumDb", faderMaximumDb);

    save();
    sendChangeMessage();
}

//==============================================================================
void AppSettings::setThemeTint (float hue, float saturation, float brightness)
{
    hue = hue - std::floor (hue);
    saturation = juce::jlimit (0.0f, 1.0f, saturation);
    brightness = juce::jlimit (0.5f, 1.5f, brightness);

    if (themeHue == hue && themeSaturation == saturation && themeBrightness == brightness)
        return;

    themeHue = hue;
    themeSaturation = saturation;
    themeBrightness = brightness;

    if (auto* user = props->getUserSettings())
    {
        user->setValue ("themeHue", static_cast<double> (themeHue));
        user->setValue ("themeSaturation", static_cast<double> (themeSaturation));
        user->setValue ("themeBrightness", static_cast<double> (themeBrightness));
    }

    save();
}

//==============================================================================
void AppSettings::setLastSettingsTabIndex (int tabIndex)
{
    if (lastSettingsTabIndex == tabIndex)
        return;

    lastSettingsTabIndex = tabIndex;

    if (auto* user = props->getUserSettings())
        user->setValue ("lastSettingsTabIndex", lastSettingsTabIndex);

    save();
}

//==============================================================================
void AppSettings::setAutoLoadPresetFile (const juce::File& file)
{
    auto path = file.getFullPathName();

    if (autoLoadPresetPath == path)
        return;

    autoLoadPresetPath = path;

    if (auto* user = props->getUserSettings())
        user->setValue ("autoLoadPresetPath", autoLoadPresetPath);

    save();
}

//==============================================================================
juce::File AppSettings::getLastPresetDirectory() const
{
    return lastPresetDirectoryPath.isEmpty() ? juce::File()
                                             : juce::File (lastPresetDirectoryPath);
}

void AppSettings::setLastPresetDirectory (const juce::File& directory)
{
    if (! directory.isDirectory())
        return;

    const auto path = directory.getFullPathName();

    if (lastPresetDirectoryPath == path)
        return;

    lastPresetDirectoryPath = path;

    if (auto* user = props->getUserSettings())
        user->setValue ("lastPresetDirectory", lastPresetDirectoryPath);

    save();
}

//==============================================================================
juce::File AppSettings::getLastStudioOneImportDirectory() const
{
    return lastStudioOneImportDirectoryPath.isEmpty()
               ? juce::File()
               : juce::File (lastStudioOneImportDirectoryPath);
}

void AppSettings::setLastStudioOneImportDirectory (const juce::File& directory)
{
    if (! directory.isDirectory())
        return;

    const auto path = directory.getFullPathName();

    if (lastStudioOneImportDirectoryPath == path)
        return;

    lastStudioOneImportDirectoryPath = path;

    if (auto* user = props->getUserSettings())
        user->setValue ("lastStudioOneImportDirectory", lastStudioOneImportDirectoryPath);

    save();
}

//==============================================================================
void AppSettings::setInputMeterStandard (int standard)
{
    standard = juce::jlimit (0, 3, standard);

    if (inputMeterStandard == standard)
        return;

    inputMeterStandard = standard;

    if (auto* user = props->getUserSettings())
        user->setValue ("inputMeterStandard", inputMeterStandard);

    save();
}

//==============================================================================
void AppSettings::setOutputMeterStandard (int standard)
{
    standard = juce::jlimit (0, 3, standard);

    if (outputMeterStandard == standard)
        return;

    outputMeterStandard = standard;

    if (auto* user = props->getUserSettings())
        user->setValue ("outputMeterStandard", outputMeterStandard);

    save();
}

//==============================================================================
void AppSettings::setPluginSelectorSearchMode (int mode)
{
    mode = juce::jlimit (0, 3, mode);

    if (pluginSelectorSearchMode == mode)
        return;

    pluginSelectorSearchMode = mode;

    if (auto* user = props->getUserSettings())
        user->setValue ("pluginSelectorSearchMode", pluginSelectorSearchMode);

    save();
}

//==============================================================================
juce::Array<int> AppSettings::getPluginSelectorColumnWidths() const
{
    juce::Array<int> defaults { 280, 180, 140 };

    if (auto* user = props->getUserSettings())
    {
        auto str = user->getValue ("pluginSelectorColumnWidths");

        if (str.isNotEmpty())
        {
            auto parts = juce::StringArray::fromTokens (str, ",", {});

            if (parts.size() == 3)
            {
                juce::Array<int> result;

                for (auto& part : parts)
                    result.add (juce::jlimit (40, 800, part.getIntValue()));

                if (result.size() == 3)
                    return result;
            }
        }
    }

    return defaults;
}

//==============================================================================
void AppSettings::setPluginSelectorColumnWidths (const juce::Array<int>& widths)
{
    if (widths.size() != 3)
        return;

    juce::String str;

    for (int i = 0; i < 3; ++i)
    {
        if (i > 0)
            str += ",";

        str += juce::String (juce::jlimit (40, 800, widths[i]));
    }

    if (auto* user = props->getUserSettings())
        user->setValue ("pluginSelectorColumnWidths", str);

    save();
}

//==============================================================================
juce::String AppSettings::getTrackLayout() const
{
    if (auto* user = props->getUserSettings())
        return user->getValue ("trackLayout", juce::String());

    return {};
}

//==============================================================================
void AppSettings::setTrackLayout (const juce::String& layoutXml)
{
    if (auto* user = props->getUserSettings())
    {
        user->setValue ("trackLayout", layoutXml);
        save();
    }
}

//==============================================================================
void AppSettings::applyLaunchOnStartup()
{
   #if JUCE_WINDOWS
    static const juce::String regPath
        = "HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run\\MiniMixer";

    if (launchOnStartup)
    {
        auto exePath = juce::File::getSpecialLocation (juce::File::currentExecutableFile)
                            .getFullPathName();
        juce::WindowsRegistry::setValue (regPath, "\"" + exePath + "\"");
    }
    else
    {
        juce::WindowsRegistry::deleteValue (regPath);
    }
   #else
    juce::ignoreUnused (launchOnStartup);
   #endif
}

//==============================================================================
juce::File AppSettings::getAppDataDirectory() const
{
   #if MINIMIXER_STANDALONE_PLUGIN
    auto dir = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                   .getChildFile ("MiniMixer")
                   .getChildFile ("VST3");
   #else
    // 主程序的所有缓存/配置/预设都放 exe 同级目录，绿色便携。
    auto dir = juce::File::getSpecialLocation (juce::File::currentExecutableFile)
                   .getParentDirectory()
                   .getChildFile ("Data");
   #endif

    if (! dir.exists())
        dir.createDirectory();

    return dir;
}

//==============================================================================
juce::File AppSettings::getPluginListFile() const
{
    return getAppDataDirectory().getChildFile ("PluginList.xml");
}

//==============================================================================
juce::File AppSettings::getDeadMansPedalFile() const
{
    return getAppDataDirectory().getChildFile ("DeadMansPedal.txt");
}

//==============================================================================
juce::File AppSettings::getPluginBlacklistFile() const
{
    return getAppDataDirectory().getChildFile ("PluginBlacklist.json");
}

//==============================================================================
juce::File AppSettings::getPresetsDirectory() const
{
    auto dir = getAppDataDirectory().getChildFile ("Presets");

    if (! dir.exists())
        dir.createDirectory();

    return dir;
}

//==============================================================================
juce::File AppSettings::getPresetFile (const juce::String& presetName) const
{
    auto safeName = presetName;
    // 去除 Windows 文件名非法字符，避免生成无效路径
    safeName = safeName.replaceCharacters ("\\/:*?\"<>|", "_________");
    return getPresetsDirectory().getChildFile (safeName + ".minimixer");
}

//==============================================================================
juce::File AppSettings::getAudioDeviceStateFile() const
{
    return getAppDataDirectory().getChildFile ("AudioDeviceState.xml");
}

//==============================================================================
void AppSettings::saveAudioDeviceState (const juce::XmlElement& stateXml) const
{
    auto file = getAudioDeviceStateFile();
    stateXml.writeTo (file);
}

//==============================================================================
std::unique_ptr<juce::XmlElement> AppSettings::loadAudioDeviceState() const
{
    auto file = getAudioDeviceStateFile();

    if (! file.existsAsFile())
        return nullptr;

    return juce::XmlDocument::parse (file);
}

//==============================================================================
void AppSettings::saveMainWindowBounds (const juce::Rectangle<int>& bounds)
{
    if (auto* user = props->getUserSettings())
    {
        user->setValue ("mainWindowBounds", bounds.toString());
        save();
    }
}

//==============================================================================
juce::Rectangle<int> AppSettings::loadMainWindowBounds() const
{
    if (auto* user = props->getUserSettings())
    {
        auto str = user->getValue ("mainWindowBounds");

        if (str.isNotEmpty())
        {
            auto parts = juce::StringArray::fromTokens (str, " ", {});

            if (parts.size() == 4)
            {
                return { parts[0].getIntValue(),
                         parts[1].getIntValue(),
                         parts[2].getIntValue(),
                         parts[3].getIntValue() };
            }
        }
    }

    return {};
}

//==============================================================================
juce::PropertiesFile* AppSettings::getPropertiesFile() const
{
    return props != nullptr ? props->getUserSettings() : nullptr;
}

//==============================================================================
void AppSettings::saveShortcutSettings()
{
    if (auto* user = props->getUserSettings())
    {
        user->setValue ("shortcutSettings", shortcutSettings.toXmlString());
        save();
    }
}

//==============================================================================
void AppSettings::loadShortcutSettings()
{
    if (auto* user = props->getUserSettings())
    {
        auto text = user->getValue ("shortcutSettings", juce::String());

        if (text.isNotEmpty())
        {
            ShortcutSettings loaded;

            if (loaded.fromXmlString (text))
                shortcutSettings = std::move (loaded);
        }
    }
}

//==============================================================================
void AppSettings::setMidiShortcutDeviceName (const juce::String& name)
{
    if (midiShortcutDeviceName == name)
        return;

    midiShortcutDeviceName = name;

    if (midiShortcutInputManager != nullptr)
        midiShortcutInputManager->setDevice (midiShortcutDeviceName);

    if (auto* user = props->getUserSettings())
        user->setValue (MidiShortcutInputManager::getSettingsKey(), midiShortcutDeviceName);

    save();
}

} // namespace minimixer
