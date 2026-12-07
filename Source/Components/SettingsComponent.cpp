#include "SettingsComponent.h"
#include "../LookAndFeel/MixerLookAndFeel.h"
#include "../Plugin/PluginRegistry.h"
#include "../Settings/AppSettings.h"
#include "../AsioVadPro/AsioVadPro.h"

#include <thread>

namespace minimixer
{

//==============================================================================
HueSlider::HueSlider()
{
    setSliderStyle (juce::Slider::LinearHorizontal);
    setTextBoxStyle (juce::Slider::TextBoxRight, true, 52, 24);
}

void HueSlider::paint (juce::Graphics& g)
{
    auto area = getLocalBounds();

    if (getTextBoxPosition() != juce::Slider::NoTextBox)
        area = getLookAndFeel().getSliderLayout (*this).sliderBounds;

    auto bar = area.toFloat().reduced (2.0f, 3.0f);

    if (bar.isEmpty())
        return;

    // 彩虹渐变：完整饱和度的色相环展开，首尾同为红色
    const auto colourAt = [] (float hue)
    {
        return juce::Colour::fromHSV (hue, 1.0f, 1.0f, 1.0f);
    };

    juce::ColourGradient gradient (colourAt (0.0f), bar.getX(), bar.getCentreY(),
                                   colourAt (1.0f), bar.getRight(), bar.getCentreY(), false);

    constexpr int stopCount = 6;

    for (int i = 1; i < stopCount; ++i)
        gradient.addColour (static_cast<double> (i) / stopCount,
                            colourAt (static_cast<float> (i) / static_cast<float> (stopCount)));

    g.setGradientFill (gradient);
    g.fillRect (bar);

    // 当前色相：圆角竖条指示器
    const auto proportion = juce::jlimit (0.0f, 1.0f,
                                         static_cast<float> (valueToProportionOfLength (getValue())));
    const auto x = bar.getX() + proportion * bar.getWidth();
    const auto marker = juce::Rectangle<float> (5.0f, bar.getHeight() - 2.0f)
                            .withCentre ({ x, bar.getCentreY() });

    g.setColour (juce::Colours::white);
    g.fillRoundedRectangle (marker, 1.5f);
    g.setColour (juce::Colours::black.withAlpha (0.75f));
    g.drawRoundedRectangle (marker, 1.5f, 1.0f);
}

//==============================================================================
SettingsComponent::SettingsComponent (juce::AudioDeviceManager& manager,
                                      BluetoothAudioManager& btMgr,
                                      AsioVadProRouter& vadRouter)
    : deviceManager (manager),
      bluetoothManager (btMgr),
      asioVadProRouter (vadRouter)
{
    // 音频设备区
    setupSectionLabel (audioSectionLabel, TRANS ("音频"));
    setupLabel (driverLabel, TRANS ("驱动"));
    setupComboBox (driverComboBox);

    setupLabel (inputDeviceLabel, TRANS ("输入设备"));
    setupComboBox (inputDeviceComboBox);

    setupLabel (outputDeviceLabel, TRANS ("输出设备"));
    setupComboBox (outputDeviceComboBox);

    setupLabel (bufferSizeLabel, TRANS ("缓冲区大小"));
    setupComboBox (bufferSizeComboBox);
    bufferSizeComboBox.setTooltip (TRANS ("缓冲区越小延迟越低，但过小可能导致爆音"));

    asioControlPanelButton.setLookAndFeel (&getLookAndFeel());
    asioControlPanelButton.setColour (juce::TextButton::buttonColourId, MixerLookAndFeel::getSurfaceColour());
    asioControlPanelButton.setColour (juce::TextButton::textColourOffId, MixerLookAndFeel::getTextColour());
    asioControlPanelButton.addListener (this);
    asioControlPanelButton.setVisible (false);
    addAndMakeVisible (asioControlPanelButton);

    // 偏好设置区
    setupLabel (controlAdjustmentPrecisionLabel, TRANS ("控件调整灵敏度"));
    controlAdjustmentPrecisionSlider.setLookAndFeel (&getLookAndFeel());
    controlAdjustmentPrecisionSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    controlAdjustmentPrecisionSlider.setTextBoxStyle (juce::Slider::TextBoxRight, true, 52, 24);
    controlAdjustmentPrecisionSlider.setColour (juce::Slider::textBoxBackgroundColourId,
                                                 MixerLookAndFeel::getBackgroundColour());
    controlAdjustmentPrecisionSlider.setRange (0.0, 4.0, 1.0);
    controlAdjustmentPrecisionSlider.setDoubleClickReturnValue (true, 2.0);
    controlAdjustmentPrecisionSlider.textFromValueFunction = [] (double value)
    {
        static const juce::StringArray labels {
            "4x", "2x", "1x", "0.5x", "0.25x"
        };
        return labels[juce::jlimit (0, 4, juce::roundToInt (value))];
    };
    // 内部值 0 对应 4x，与滑块初始值相同；显式刷新文本，避免再次打开时仍显示 "0"。
    controlAdjustmentPrecisionSlider.setNumDecimalPlacesToDisplay (0);
    controlAdjustmentPrecisionSlider.setTooltip (
        TRANS ("统一控制轨道推子、旋钮、发送音量/Pan 与 MiniMixer 控件；倍率越小，拖动越精细。"));
    controlAdjustmentPrecisionSlider.onValueChange = [this]
    {
        if (! updatingUI)
            AppSettings::getInstance().setControlAdjustmentPrecision (
                juce::roundToInt (controlAdjustmentPrecisionSlider.getValue()));
    };
    addAndMakeVisible (controlAdjustmentPrecisionSlider);

    // 界面整体色调：颜色偏向 / 饱和度 / 明度
    setupLabel (themeHueLabel, TRANS ("主色调"));
    setupThemeSlider (themeHueSlider, 0.0, 360.0, 0.0);
    themeHueSlider.textFromValueFunction = [] (double value)
    {
        return juce::String (juce::roundToInt (value)) + juce::String::fromUTF8 ("°");
    };
    themeHueSlider.setTooltip (TRANS ("调整整个主窗口颜色的色相偏向。"));

    setupLabel (themeSaturationLabel, TRANS ("饱和度"));
    setupThemeSlider (themeSaturationSlider, 0.0, 100.0, 0.0);
    themeSaturationSlider.textFromValueFunction = [] (double value)
    {
        return juce::String (juce::roundToInt (value)) + "%";
    };
    themeSaturationSlider.setTooltip (TRANS ("调整整体颜色的浓度；0% 为原始中性灰。"));

    setupLabel (themeBrightnessLabel, TRANS ("明暗度"));
    setupThemeSlider (themeBrightnessSlider, 50.0, 150.0, 100.0);
    themeBrightnessSlider.textFromValueFunction = [] (double value)
    {
        return juce::String (juce::roundToInt (value)) + "%";
    };
    themeBrightnessSlider.setTooltip (
        TRANS ("调整整体颜色的亮暗；100% 为原始亮度，数值越高组件越浅、越低越暗；文字自动使用黑色或白色以保证可读。"));

    setupLabel (faderMaximumLabel, TRANS ("推子上限"));
    faderMaximumComboBox.addItem ("0 dB", 1);
    faderMaximumComboBox.addItem ("6 dB", 2);
    faderMaximumComboBox.addItem ("12 dB", 3);
    setupComboBox (faderMaximumComboBox);
    faderMaximumComboBox.setTooltip (TRANS ("设置推子拉到最上方时的最大增益。"));

    setupToggleButton (launchOnStartupToggle,   TRANS ("开机启动"));
    setupToggleButton (startMinimizedToggle,    TRANS ("启动时最小化"));
    setupToggleButton (minimizeToTrayToggle,    TRANS ("最小化到系统托盘"));

    setupToggleButton (suspendPluginsOnBypassToggle,
                       TRANS ("旁路时释放插件实例以节省内存"));
    suspendPluginsOnBypassToggle.setTooltip (
        TRANS ("开启后，被旁路的进程内插件会保存状态并销毁实例；取消旁路时重新创建实例并恢复状态。重新加载可能需要一定时间。默认关闭。"));

    setupToggleButton (sandboxPluginsToggle,
                       TRANS ("在独立进程中加载插件（沙箱）"));
    sandboxPluginsToggle.setTooltip (
        TRANS ("开启后，之后加载的 VST3 插件会运行在独立的宿主进程（MiniMixerSandboxHost.exe）中，"
               "单个插件崩溃或卡死不会影响主程序。需要在主程序同目录存在该宿主程序；"
               "已加载的插件需重新加载后才会切换；沙箱暂不支持侧链、MIDI 与参数自动化。默认关闭。"));

    setupToggleButton (hideTrackRoutingToggle,
                       TRANS ("隐藏轨道顶部的输入/输出选择"));
    hideTrackRoutingToggle.setTooltip (
        TRANS ("隐藏通道条顶部的输入与输出路由下拉框，为插件与推子留出更多空间。"));

    setupToggleButton (hideRackScrollbarsToggle,
                       TRANS ("不显示插件槽/发送区的滚动条"));
    hideRackScrollbarsToggle.setTooltip (
        TRANS ("隐藏滚动条且不再为其预留宽度；内容被裁切时仍可使用鼠标滚轮滚动。"));

    // 插件 / 快捷键 / 关于页面内嵌到选项卡
    pluginManagerPage = std::make_unique<PluginManagerComponent>();

    shortcutsPage = std::make_unique<ShortcutsSettingsComponent>();
    shortcutsPage->addListener (this);
    shortcutsViewport.setViewedComponent (shortcutsPage.get(), false);
    shortcutsViewport.setScrollBarsShown (true, true);
    shortcutsViewport.setScrollOnDragMode (juce::Viewport::ScrollOnDragMode::never);

    shortcutsTabPage.addAndMakeVisible (shortcutsViewport);
    shortcutsTabPage.addAndMakeVisible (shortcutsFooter);
    shortcutsTabPage.onResize = [this] { layoutShortcutsTab(); };

    aboutPage = std::make_unique<AboutComponent>();
    aboutPage->setCloseButtonVisible (false);

    // 虚拟音频驱动页面
    virtualDriverTitleLabel.setText (TRANS ("ASIOVADPRO 虚拟音频驱动"), juce::dontSendNotification);
    virtualDriverTitleLabel.setFont (juce::Font (juce::FontOptions (18.0f)).boldened());
    virtualDriverTitleLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getAccentColour());
    virtualDriverPage.addAndMakeVisible (virtualDriverTitleLabel);

    virtualDriverDescriptionLabel.setText (
        TRANS ("安装后提供 Speakers 01–04 与 Mix 01–04 四对虚拟音频端点。\n"
               "每路播放端点为 8 声道，录音端点为立体声；轨道输入、输出和发送均可独立选择。\n"
               "驱动使用公开有效签名，无需导入自签证书或禁用驱动强制签名。"),
        juce::dontSendNotification);
    virtualDriverDescriptionLabel.setFont (juce::Font (juce::FontOptions (14.0f)));
    virtualDriverDescriptionLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getTextColour());
    virtualDriverDescriptionLabel.setJustificationType (juce::Justification::topLeft);
    virtualDriverPage.addAndMakeVisible (virtualDriverDescriptionLabel);

    virtualDriverStatusLabel.setFont (juce::Font (juce::FontOptions (14.0f)).boldened());
    virtualDriverStatusLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getTextColour());
    virtualDriverPage.addAndMakeVisible (virtualDriverStatusLabel);

    for (auto* button : { &installVirtualDriverButton, &uninstallVirtualDriverButton })
    {
        button->setLookAndFeel (&getLookAndFeel());
        button->setColour (juce::TextButton::buttonColourId, MixerLookAndFeel::getSurfaceColour());
        button->setColour (juce::TextButton::textColourOffId, MixerLookAndFeel::getTextColour());
        button->addListener (this);
        virtualDriverPage.addAndMakeVisible (*button);
    }

    // 音频与偏好设置分别放在独立选项卡页
    audioPage.addAndMakeVisible (audioSectionLabel);
    audioPage.addAndMakeVisible (driverLabel);
    audioPage.addAndMakeVisible (driverComboBox);
    audioPage.addAndMakeVisible (inputDeviceLabel);
    audioPage.addAndMakeVisible (inputDeviceComboBox);
    audioPage.addAndMakeVisible (outputDeviceLabel);
    audioPage.addAndMakeVisible (outputDeviceComboBox);
    audioPage.addAndMakeVisible (bufferSizeLabel);
    audioPage.addAndMakeVisible (bufferSizeComboBox);
    audioPage.addAndMakeVisible (asioControlPanelButton);

    preferencesPage.addAndMakeVisible (controlAdjustmentPrecisionLabel);
    preferencesPage.addAndMakeVisible (controlAdjustmentPrecisionSlider);
    preferencesPage.addAndMakeVisible (faderMaximumLabel);
    preferencesPage.addAndMakeVisible (faderMaximumComboBox);
    preferencesPage.addAndMakeVisible (themeHueLabel);
    preferencesPage.addAndMakeVisible (themeHueSlider);
    preferencesPage.addAndMakeVisible (themeSaturationLabel);
    preferencesPage.addAndMakeVisible (themeSaturationSlider);
    preferencesPage.addAndMakeVisible (themeBrightnessLabel);
    preferencesPage.addAndMakeVisible (themeBrightnessSlider);
    preferencesPage.addAndMakeVisible (launchOnStartupToggle);
    preferencesPage.addAndMakeVisible (startMinimizedToggle);
    preferencesPage.addAndMakeVisible (minimizeToTrayToggle);
    preferencesPage.addAndMakeVisible (suspendPluginsOnBypassToggle);
    preferencesPage.addAndMakeVisible (sandboxPluginsToggle);
    preferencesPage.addAndMakeVisible (hideTrackRoutingToggle);
    preferencesPage.addAndMakeVisible (hideRackScrollbarsToggle);

    addAndMakeVisible (tabs);
    tabs.addTab (TRANS ("偏好设置"), MixerLookAndFeel::getBackgroundColour(), &preferencesPage, false);
    tabs.addTab (TRANS ("音频"), MixerLookAndFeel::getBackgroundColour(), &audioPage, false);
    tabs.addTab (TRANS ("ASIOVADPRO"), MixerLookAndFeel::getBackgroundColour(), &virtualDriverPage, false);
    tabs.addTab (TRANS ("插件"), MixerLookAndFeel::getBackgroundColour(),
                 pluginManagerPage.get(), false);
    tabs.addTab (TRANS ("快捷键"), MixerLookAndFeel::getBackgroundColour(),
                 &shortcutsTabPage, false);
    tabs.addTab (TRANS ("关于"), MixerLookAndFeel::getBackgroundColour(),
                 aboutPage.get(), false);
    tabs.setCurrentTabIndex (juce::jlimit (0, tabs.getNumTabs() - 1,
                                          AppSettings::getInstance().getLastSettingsTabIndex()));

    // 快捷键页底部固定按钮栏：重置为默认值 + 应用（不随页面内容滚动）
    shortcutsResetButton.setLookAndFeel (&getLookAndFeel());
    shortcutsResetButton.setColour (juce::TextButton::buttonColourId, MixerLookAndFeel::getSurfaceColour());
    shortcutsResetButton.setColour (juce::TextButton::textColourOffId, MixerLookAndFeel::getTextColour());
    shortcutsResetButton.onClick = [this] { shortcutsPage->resetAllToDefaults(); };

    shortcutsApplyButton.setLookAndFeel (&getLookAndFeel());
    shortcutsApplyButton.setColour (juce::TextButton::buttonColourId, MixerLookAndFeel::getAccentColour());
    shortcutsApplyButton.setColour (juce::TextButton::textColourOffId, juce::Colours::white);
    shortcutsApplyButton.onClick = [this] { shortcutsPage->applyAllChanges(); };

    shortcutsFooter.addAndMakeVisible (shortcutsResetButton);
    shortcutsFooter.addAndMakeVisible (shortcutsApplyButton);

    auto& settings = AppSettings::getInstance();
    updatingUI = true;
    launchOnStartupToggle.setToggleState   (settings.getLaunchOnStartup(),   juce::dontSendNotification);
    startMinimizedToggle.setToggleState    (settings.getStartMinimized(),    juce::dontSendNotification);
    minimizeToTrayToggle.setToggleState    (settings.getMinimizeToTray(),    juce::dontSendNotification);
    suspendPluginsOnBypassToggle.setToggleState (settings.getSuspendPluginsOnBypass(), juce::dontSendNotification);
    sandboxPluginsToggle.setToggleState (settings.getSandboxPlugins(), juce::dontSendNotification);
    hideTrackRoutingToggle.setToggleState (settings.getHideTrackRouting(), juce::dontSendNotification);
    hideRackScrollbarsToggle.setToggleState (settings.getHideRackScrollbars(), juce::dontSendNotification);
    controlAdjustmentPrecisionSlider.setValue (settings.getControlAdjustmentPrecision(),
                                                juce::dontSendNotification);
    themeHueSlider.setValue (settings.getThemeHue() * 360.0, juce::dontSendNotification);
    themeSaturationSlider.setValue (settings.getThemeSaturation() * 100.0,
                                    juce::dontSendNotification);
    themeBrightnessSlider.setValue (settings.getThemeBrightness() * 100.0,
                                    juce::dontSendNotification);
    faderMaximumComboBox.setSelectedId (settings.getFaderMaximumDb() == 0 ? 1
                                        : settings.getFaderMaximumDb() == 6 ? 2 : 3,
                                        juce::dontSendNotification);
    updatingUI = false;

    deviceManager.addChangeListener (this);
    PluginRegistry::getInstance().getKnownPluginList().addChangeListener (this);

    refreshDriverList();
    refreshDeviceLists();
    updateUIFromSetup();
    refreshVirtualDriverStatus();
}

//==============================================================================
SettingsComponent::~SettingsComponent()
{
    stopTimer();
    flushThemeSettings();
    AppSettings::getInstance().setLastSettingsTabIndex (tabs.getCurrentTabIndex());
    deviceManager.removeChangeListener (this);
    PluginRegistry::getInstance().getKnownPluginList().removeChangeListener (this);
}

//==============================================================================
void SettingsComponent::grabInitialFocus()
{
    driverComboBox.grabKeyboardFocus();
}

//==============================================================================
void SettingsComponent::setupThemeSlider (juce::Slider& slider, double minValue,
                                          double maxValue, double defaultValue)
{
    slider.setLookAndFeel (&getLookAndFeel());
    slider.setSliderStyle (juce::Slider::LinearHorizontal);
    slider.setTextBoxStyle (juce::Slider::TextBoxRight, true, 52, 24);
    slider.setColour (juce::Slider::textBoxBackgroundColourId,
                      MixerLookAndFeel::getBackgroundColour());
    slider.setRange (minValue, maxValue, 1.0);
    slider.setDoubleClickReturnValue (true, defaultValue);
    slider.setNumDecimalPlacesToDisplay (0);
    slider.onValueChange = [this] { applyThemeFromSliders(); };
}

//==============================================================================
void SettingsComponent::applyThemeFromSliders()
{
    if (updatingUI)
        return;

    MixerLookAndFeel::setThemeTint (static_cast<float> (themeHueSlider.getValue() / 360.0),
                                    static_cast<float> (themeSaturationSlider.getValue() / 100.0),
                                    static_cast<float> (themeBrightnessSlider.getValue() / 100.0));

    // 设置页背景与主窗口一起实时刷新
    for (int i = 0; i < tabs.getNumTabs(); ++i)
        tabs.setTabBackgroundColour (i, MixerLookAndFeel::getBackgroundColour());

    if (auto* top = getTopLevelComponent())
    {
        MixerLookAndFeel::refreshThemeColours (*top);
        top->repaint();
    }

    // 拖动过程中频繁触发，延迟合并写入设置文件
    themeSavePending = true;
    startTimer (400);
}

//==============================================================================
void SettingsComponent::flushThemeSettings()
{
    if (! themeSavePending)
        return;

    themeSavePending = false;

    AppSettings::getInstance().setThemeTint (
        static_cast<float> (themeHueSlider.getValue() / 360.0),
        static_cast<float> (themeSaturationSlider.getValue() / 100.0),
        static_cast<float> (themeBrightnessSlider.getValue() / 100.0));
}

//==============================================================================
void SettingsComponent::timerCallback()
{
    stopTimer();
    flushThemeSettings();
}

//==============================================================================
void SettingsComponent::resized()
{
    tabs.setBounds (getLocalBounds());
    layoutPreferencesPage();
    layoutAudioPage();

    auto driverBounds = virtualDriverPage.getLocalBounds().reduced (24, 20);
    virtualDriverTitleLabel.setBounds (driverBounds.removeFromTop (32));
    driverBounds.removeFromTop (8);
    virtualDriverDescriptionLabel.setBounds (driverBounds.removeFromTop (92));
    driverBounds.removeFromTop (12);
    virtualDriverStatusLabel.setBounds (driverBounds.removeFromTop (30));
    driverBounds.removeFromTop (14);
    auto driverButtonRow = driverBounds.removeFromTop (34);
    installVirtualDriverButton.setBounds (driverButtonRow.removeFromLeft (170));
    driverButtonRow.removeFromLeft (12);
    uninstallVirtualDriverButton.setBounds (driverButtonRow.removeFromLeft (170));

    // 蓝牙页面布局
    auto btBounds = bluetoothPage.getLocalBounds().reduced (16, 12).withTrimmedTop (4);
    const int rowHeight = 28;
    const int gap = 8;

    // 标题 + 描述
    bluetoothTitleLabel.setBounds (btBounds.removeFromTop (rowHeight));
    btBounds.removeFromTop (gap / 2);

    auto descRow = btBounds.removeFromTop (rowHeight);
    bluetoothDescLabel.setBounds (descRow);
    btBounds.removeFromTop (gap);

    // 刷新 + 打开系统设置 按钮行
    auto buttonRow = btBounds.removeFromTop (rowHeight);
    bluetoothOpenSystemSettingsButton.setBounds (buttonRow.removeFromRight (juce::jmin (200, buttonRow.getWidth() / 2)));
    buttonRow.removeFromRight (gap);
    bluetoothRefreshButton.setBounds (buttonRow.removeFromRight (juce::jmin (140, buttonRow.getWidth() / 2)));
    btBounds.removeFromTop (gap);

    // 状态标签
    auto statusRow = btBounds.removeFromTop (rowHeight);
    bluetoothStatusLabel.setBounds (statusRow);
    btBounds.removeFromTop (gap);

    // 设备列表（占剩余空间）
    bluetoothDeviceList.setBounds (btBounds);
}

//==============================================================================
void SettingsComponent::layoutShortcutsTab()
{
    auto area = shortcutsTabPage.getLocalBounds();

    // 底部固定按钮栏：应用靠右，重置为默认值紧邻其左
    auto footerBounds = area.removeFromBottom (52);
    shortcutsFooter.setBounds (footerBounds);

    // 注意：按钮是 shortcutsFooter 的子组件，必须用底栏的局部坐标，
    // 不能用 footerBounds（那是父组件坐标，会把按钮偏出底栏被裁剪）
    auto row = shortcutsFooter.getLocalBounds().reduced (16, 9);

    shortcutsApplyButton.setBounds (row.removeFromRight (110));
    row.removeFromRight (10);
    shortcutsResetButton.setBounds (row.removeFromRight (130));

    shortcutsViewport.setBounds (area);
}

//==============================================================================
void SettingsComponent::layoutAudioPage()
{
    auto bounds = audioPage.getLocalBounds().reduced (16, 12).withTrimmedTop (4);
    const auto labelWidth = juce::jmin (120, bounds.getWidth() / 3);
    constexpr int rowHeight = 28;
    constexpr int gap = 6;

    auto layoutRow = [&] (juce::Component& left, juce::Component& right)
    {
        auto row = bounds.removeFromTop (rowHeight);
        left.setBounds (row.removeFromLeft (labelWidth));
        row.removeFromLeft (gap);
        right.setBounds (row);
        bounds.removeFromTop (gap);
    };

    auto layoutFullRow = [&] (juce::Component& comp)
    {
        comp.setBounds (bounds.removeFromTop (rowHeight));
        bounds.removeFromTop (gap);
    };

    layoutFullRow (audioSectionLabel);
    layoutRow (driverLabel, driverComboBox);

    if (isAsioMode())
    {
        auto row = bounds.removeFromTop (rowHeight);
        inputDeviceLabel.setBounds (row.removeFromLeft (labelWidth));
        row.removeFromLeft (gap);

        const auto buttonWidth = juce::jmin (150, row.getWidth());
        auto buttonArea = row.removeFromRight (buttonWidth);
        row.removeFromRight (gap);
        inputDeviceComboBox.setBounds (row);
        asioControlPanelButton.setBounds (buttonArea);
        bounds.removeFromTop (gap);
    }
    else
    {
        layoutRow (inputDeviceLabel, inputDeviceComboBox);
        layoutRow (outputDeviceLabel, outputDeviceComboBox);
    }

    layoutRow (bufferSizeLabel, bufferSizeComboBox);
}

//==============================================================================
void SettingsComponent::layoutPreferencesPage()
{
    auto bounds = preferencesPage.getLocalBounds().reduced (16, 16);
    constexpr int rowHeight = 28;
    constexpr int gap = 10;

    auto sensitivityRow = bounds.removeFromTop (rowHeight);
    controlAdjustmentPrecisionLabel.setBounds (sensitivityRow.removeFromLeft (120));
    sensitivityRow.removeFromLeft (8);
    controlAdjustmentPrecisionSlider.setBounds (
        sensitivityRow.withWidth (juce::jmin (260, sensitivityRow.getWidth())));
    bounds.removeFromTop (gap);

    auto faderMaximumRow = bounds.removeFromTop (rowHeight);
    faderMaximumLabel.setBounds (faderMaximumRow.removeFromLeft (120));
    faderMaximumRow.removeFromLeft (8);
    faderMaximumComboBox.setBounds (faderMaximumRow.removeFromLeft (120));
    bounds.removeFromTop (gap);

    auto layoutThemeRow = [&bounds, rowHeight, gap] (juce::Label& label, juce::Slider& slider)
    {
        auto row = bounds.removeFromTop (rowHeight);
        label.setBounds (row.removeFromLeft (120));
        row.removeFromLeft (8);
        slider.setBounds (row.withWidth (juce::jmin (260, row.getWidth())));
        bounds.removeFromTop (gap);
    };

    layoutThemeRow (themeHueLabel, themeHueSlider);
    layoutThemeRow (themeSaturationLabel, themeSaturationSlider);
    layoutThemeRow (themeBrightnessLabel, themeBrightnessSlider);

    for (auto* toggle : { &launchOnStartupToggle, &startMinimizedToggle, &minimizeToTrayToggle,
                          &suspendPluginsOnBypassToggle, &sandboxPluginsToggle,
                          &hideTrackRoutingToggle, &hideRackScrollbarsToggle })
    {
        toggle->setBounds (bounds.removeFromTop (rowHeight));
        bounds.removeFromTop (gap);
    }
}

//==============================================================================
void SettingsComponent::refreshVirtualDriverStatus()
{
    const auto installed = isVirtualDriverInstalled();
    const auto packageAvailable = hasVirtualDriverPackage();

    juce::String status = installed ? TRANS ("状态：已安装") : TRANS ("状态：未安装");
    if (! installed && ! packageAvailable)
        status += TRANS ("（驱动包不可用）");

    virtualDriverStatusLabel.setText (status, juce::dontSendNotification);
    virtualDriverStatusLabel.setColour (juce::Label::textColourId,
        installed ? MixerLookAndFeel::getAccentColour() : MixerLookAndFeel::getTextColour());

    installVirtualDriverButton.setEnabled (! virtualDriverOperationInProgress
                                           && ! installed && packageAvailable);
    uninstallVirtualDriverButton.setEnabled (! virtualDriverOperationInProgress && installed);
}

//==============================================================================
void SettingsComponent::startVirtualDriverOperation (VirtualDriverOperation operation)
{
    if (virtualDriverOperationInProgress)
        return;

    const auto installing = operation == VirtualDriverOperation::install;
    if (installing && isVirtualDriverInstalled())
    {
        refreshVirtualDriverStatus();
        return;
    }
    if (! installing && ! isVirtualDriverInstalled())
    {
        refreshVirtualDriverStatus();
        return;
    }

    virtualDriverOperationInProgress = true;
    installVirtualDriverButton.setEnabled (false);
    uninstallVirtualDriverButton.setEnabled (false);
    virtualDriverStatusLabel.setText (TRANS ("状态：等待管理员授权…"), juce::dontSendNotification);

    juce::String errorMessage;
    auto* processHandle = launchVirtualDriverOperation (operation, errorMessage);
    if (processHandle == nullptr)
    {
        virtualDriverOperationInProgress = false;
        refreshVirtualDriverStatus();
        virtualDriverStatusLabel.setText (TRANS ("状态：操作未启动"), juce::dontSendNotification);

        if (errorMessage != TRANS ("已取消管理员授权。"))
            juce::AlertWindow::showMessageBoxAsync (juce::AlertWindow::WarningIcon,
                                                    TRANS ("虚拟驱动操作"), errorMessage);
        return;
    }

    virtualDriverStatusLabel.setText (installing ? TRANS ("状态：正在安装，请稍候…")
                                                 : TRANS ("状态：正在卸载，请稍候…"),
                                      juce::dontSendNotification);

    std::thread ([safeThis = juce::Component::SafePointer<SettingsComponent> (this), processHandle]
    {
        const auto exitCode = waitForVirtualDriverOperation (processHandle);
        if (auto* messageManager = juce::MessageManager::getInstanceWithoutCreating())
        {
            messageManager->callAsync ([safeThis, exitCode]
            {
                if (safeThis == nullptr)
                    return;

                safeThis->virtualDriverOperationInProgress = false;
                safeThis->refreshVirtualDriverStatus();
                safeThis->refreshDeviceLists();
                safeThis->updateUIFromSetup();

                if (exitCode == 2)
                    safeThis->virtualDriverStatusLabel.setText (
                        TRANS ("状态：操作完成，请手动重启 Windows"), juce::dontSendNotification);
                else if (exitCode != 0)
                    safeThis->virtualDriverStatusLabel.setText (
                        TRANS ("状态：操作未完成，请查看错误提示"), juce::dontSendNotification);
            });
        }
    }).detach();
}

//==============================================================================
void SettingsComponent::comboBoxChanged (juce::ComboBox* comboBox)
{
    if (updatingUI)
        return;

    if (comboBox == &faderMaximumComboBox)
    {
        static constexpr int maximums[] { 0, 6, 12 };
        const auto index = faderMaximumComboBox.getSelectedId() - 1;

        if (juce::isPositiveAndBelow (index, 3))
            AppSettings::getInstance().setFaderMaximumDb (maximums[index]);

        notifyPreferencesChanged();
        return;
    }

    if (comboBox == &driverComboBox)
    {
        auto typeIndex = driverComboBox.getSelectedId() - 1;
        auto& types = deviceManager.getAvailableDeviceTypes();

        if (juce::isPositiveAndBelow (typeIndex, types.size()))
        {
            updatingUI = true;
            deviceManager.setCurrentAudioDeviceType (types[typeIndex]->getTypeName(), true);
            const auto setup = deviceManager.getAudioDeviceSetup();
            asioVadProRouter.prepareMainDevice (setup.inputDeviceName, setup.outputDeviceName);
            asioVadProRouter.finishMainDevice();
            refreshDeviceLists();
            updateUIFromSetup();
            updatingUI = false;
        }
    }
    else if (comboBox == &inputDeviceComboBox && isAsioMode())
    {
        // ASIO 模式下 input 下拉框实际上用于选择单一 ASIO 设备
        // 选择后需要同时更新 input/output 设备名
        applyAsioDeviceSelection();
    }
    else if (comboBox == &bufferSizeComboBox)
    {
        auto setup = deviceManager.getAudioDeviceSetup();
        setup.bufferSize = bufferSizeComboBox.getSelectedId();

        auto error = applyDeviceSetup (setup);

        if (error.isNotEmpty())
        {
            juce::AlertWindow::showMessageBoxAsync (juce::AlertWindow::WarningIcon,
                                                    TRANS ("音频设备错误"),
                                                    error);
        }

        updateUIFromSetup();
        notifyAudioSettingsChanged();
    }
    else
    {
        applyAudioSetup();
    }
}

//==============================================================================
void SettingsComponent::buttonClicked (juce::Button* button)
{
    if (updatingUI)
        return;

    auto& settings = AppSettings::getInstance();

    if (button == &installVirtualDriverButton)
    {
        startVirtualDriverOperation (VirtualDriverOperation::install);
        return;
    }
    if (button == &uninstallVirtualDriverButton)
    {
        const auto options = juce::MessageBoxOptions()
            .withIconType (juce::MessageBoxIconType::WarningIcon)
            .withTitle (TRANS ("卸载 ASIOVADPRO"))
            .withMessage (TRANS ("将移除 ASIOVADPRO 虚拟音频设备及驱动包。请先关闭正在使用这些端点的其他应用。"))
            .withButton (TRANS ("卸载"), 1)
            .withButton (TRANS ("取消"), 0)
            .withAssociatedComponent (this);

        juce::AlertWindow::showAsync (options,
            [safeThis = juce::Component::SafePointer<SettingsComponent> (this)] (int result)
        {
            if (result == 1 && safeThis != nullptr)
                safeThis->startVirtualDriverOperation (VirtualDriverOperation::uninstall);
        });
        return;
    }

    if (button == &launchOnStartupToggle)
    {
        settings.setLaunchOnStartup (launchOnStartupToggle.getToggleState());
    }
    else if (button == &startMinimizedToggle)
    {
        settings.setStartMinimized (startMinimizedToggle.getToggleState());
    }
    else if (button == &minimizeToTrayToggle)
    {
        settings.setMinimizeToTray (minimizeToTrayToggle.getToggleState());
    }
    else if (button == &suspendPluginsOnBypassToggle)
    {
        settings.setSuspendPluginsOnBypass (suspendPluginsOnBypassToggle.getToggleState());
        // 立即应用到当前已旁路的进程内插件。
        notifyPreferencesChanged();
    }
    else if (button == &sandboxPluginsToggle)
    {
        settings.setSandboxPlugins (sandboxPluginsToggle.getToggleState());
    }
    else if (button == &hideTrackRoutingToggle)
    {
        settings.setHideTrackRouting (hideTrackRoutingToggle.getToggleState());
    }
    else if (button == &hideRackScrollbarsToggle)
    {
        settings.setHideRackScrollbars (hideRackScrollbarsToggle.getToggleState());
    }
    if (button == &asioControlPanelButton)
    {
        openAsioControlPanel();
        return;
    }
    else if (button == &bluetoothRefreshButton)
    {
        bluetoothManager.refreshDevices();
        refreshBluetoothDeviceList();
        return;
    }
    else if (button == &bluetoothOpenSystemSettingsButton)
    {
        // 打开 Windows 蓝牙设置页面
        juce::URL ("ms-settings:bluetooth").launchInDefaultBrowser();
        return;
    }

    notifyPreferencesChanged();
}

//==============================================================================
void SettingsComponent::changeListenerCallback (juce::ChangeBroadcaster* source)
{
    if (source == &deviceManager)
    {
        if (updatingUI)
            return;

        updateUIFromSetup();
        return;
    }

    if (source == &PluginRegistry::getInstance().getKnownPluginList())
    {
        PluginRegistry::getInstance().saveList();
        return;
    }
}

//==============================================================================
void SettingsComponent::setupComboBox (juce::ComboBox& comboBox)
{
    comboBox.setLookAndFeel (&getLookAndFeel());
    comboBox.addListener (this);
    addAndMakeVisible (comboBox);
}

//==============================================================================
void SettingsComponent::setupLabel (juce::Label& label, const juce::String& text)
{
    label.setText (text, juce::dontSendNotification);
    label.setFont (juce::Font (juce::FontOptions (14.0f)));
    label.setColour (juce::Label::textColourId, MixerLookAndFeel::getTextColour());
    label.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (label);
}

//==============================================================================
void SettingsComponent::setupSectionLabel (juce::Label& label, const juce::String& text)
{
    label.setText (text, juce::dontSendNotification);
    label.setFont (juce::Font (juce::FontOptions (14.0f)).boldened());
    label.setColour (juce::Label::textColourId, MixerLookAndFeel::getAccentColour());
    label.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (label);
}

//==============================================================================
void SettingsComponent::setupToggleButton (juce::ToggleButton& button, const juce::String& text)
{
    button.setButtonText (text);
    button.setLookAndFeel (&getLookAndFeel());
    button.setColour (juce::ToggleButton::textColourId, MixerLookAndFeel::getTextColour());
    button.addListener (this);
    addAndMakeVisible (button);
}

//==============================================================================
void SettingsComponent::refreshDriverList()
{
    driverComboBox.clear (juce::dontSendNotification);

    auto& types = deviceManager.getAvailableDeviceTypes();
    for (int i = 0; i < types.size(); ++i)
        driverComboBox.addItem (types[i]->getTypeName(), i + 1);
}

//==============================================================================
void SettingsComponent::refreshDeviceLists()
{
    allDeviceNames.clear();
    deviceIsInput.clear();
    deviceIsOutput.clear();

    inputDeviceComboBox.clear (juce::dontSendNotification);
    outputDeviceComboBox.clear (juce::dontSendNotification);

    auto* type = getCurrentDeviceType();
    if (type == nullptr)
        return;

    type->scanForDevices();

    if (isAsioMode())
    {
        // ASIO 模式下 input 下拉框用于选择单一 ASIO 设备
        auto names = type->getDeviceNames (true);

        for (auto& name : names)
        {
            if (allDeviceNames.indexOf (name) < 0)
            {
                allDeviceNames.add (name);
                deviceIsInput.add (true);
                deviceIsOutput.add (true);
            }
        }

        // 若输入列表为空，尝试输出列表（ASIO 通常一致，但为防万一）
        if (allDeviceNames.isEmpty())
        {
            names = type->getDeviceNames (false);

            for (auto& name : names)
            {
                if (allDeviceNames.indexOf (name) < 0)
                {
                    allDeviceNames.add (name);
                    deviceIsInput.add (true);
                    deviceIsOutput.add (true);
                }
            }
        }

        for (int i = 0; i < allDeviceNames.size(); ++i)
            inputDeviceComboBox.addItem (allDeviceNames[i], i + 1);

        return;
    }

    auto inputNames = type->getDeviceNames (true);
    auto outputNames = type->getDeviceNames (false);

    // 合并输入设备名
    for (auto& name : inputNames)
    {
        auto idx = allDeviceNames.indexOf (name);
        if (idx < 0)
        {
            allDeviceNames.add (name);
            deviceIsInput.add (true);
            deviceIsOutput.add (false);
        }
        else
        {
            deviceIsInput.set (idx, true);
        }
    }

    // 合并输出设备名
    for (auto& name : outputNames)
    {
        auto idx = allDeviceNames.indexOf (name);
        if (idx < 0)
        {
            allDeviceNames.add (name);
            deviceIsInput.add (false);
            deviceIsOutput.add (true);
        }
        else
        {
            deviceIsOutput.set (idx, true);
        }
    }

    for (int i = 0; i < allDeviceNames.size(); ++i)
    {
        const auto displayName = getDisplayNameForDevice (i);

        if (deviceIsInput[i])
            inputDeviceComboBox.addItem (displayName, i + 1);

        if (deviceIsOutput[i])
            outputDeviceComboBox.addItem (displayName, i + 1);
    }
}

//==============================================================================
void SettingsComponent::refreshBufferSizeList()
{
    bufferSizeComboBox.clear (juce::dontSendNotification);

    auto* device = deviceManager.getCurrentAudioDevice();
    auto setup = deviceManager.getAudioDeviceSetup();
    const int current = setup.bufferSize;

    juce::Array<int> sizes;

    if (device != nullptr)
        sizes = device->getAvailableBufferSizes();

    if (sizes.isEmpty())
        sizes.add (current > 0 ? current : 512);

    sizes.sort();

    for (auto size : sizes)
        bufferSizeComboBox.addItem (juce::String (size) + " " + TRANS ("采样"), size);

    bufferSizeComboBox.setSelectedId (current, juce::dontSendNotification);
    bufferSizeComboBox.setEnabled (device != nullptr);
}

//==============================================================================
juce::String SettingsComponent::applyDeviceSetup (const juce::AudioDeviceManager::AudioDeviceSetup& setup)
{
    // 新设备若是 ASIOVADPRO，先在 JUCE 打开 WASAPI 端点前 Attach；
    // 旧设备的 lease 到设置完成后才释放，避免关闭过程中提前 Detach。
    asioVadProRouter.prepareMainDevice (setup.inputDeviceName, setup.outputDeviceName);
    const auto error = deviceManager.setAudioDeviceSetup (setup, true);
    asioVadProRouter.finishMainDevice();
    return error;
}

//==============================================================================
void SettingsComponent::applyAudioSetup()
{
    if (updatingUI)
        return;

    const auto oldSetup = deviceManager.getAudioDeviceSetup();
    auto setup = oldSetup;

    const auto inputId = inputDeviceComboBox.getSelectedId();
    const auto outputId = outputDeviceComboBox.getSelectedId();

    if (juce::isPositiveAndBelow (inputId - 1, allDeviceNames.size()))
        setup.inputDeviceName = allDeviceNames[inputId - 1];

    if (juce::isPositiveAndBelow (outputId - 1, allDeviceNames.size()))
        setup.outputDeviceName = allDeviceNames[outputId - 1];

    // 切换设备时，采样率/缓冲区跟随声卡驱动当前值，不要把旧设备的值强加给新设备。
    // JUCE setAudioDeviceSetup：sampleRate=0 → 用设备默认采样率，bufferSize=0 → 用设备默认 bufferSize。
    const bool deviceChanged = (setup.inputDeviceName  != oldSetup.inputDeviceName)
                            || (setup.outputDeviceName != oldSetup.outputDeviceName);

    if (deviceChanged)
    {
        setup.sampleRate = 0;
        setup.bufferSize = 0;
    }

    auto error = applyDeviceSetup (setup);

    if (error.isNotEmpty())
    {
        juce::AlertWindow::showMessageBoxAsync (juce::AlertWindow::WarningIcon,
                                                TRANS ("音频设备错误"),
                                                error);
    }

    notifyAudioSettingsChanged();
}

//==============================================================================
void SettingsComponent::applyAsioDeviceSelection()
{
    if (updatingUI)
        return;

    const auto oldSetup = deviceManager.getAudioDeviceSetup();
    auto setup = oldSetup;

    auto inputId = inputDeviceComboBox.getSelectedId();
    if (juce::isPositiveAndBelow (inputId - 1, allDeviceNames.size()))
    {
        // ASIO 设备同时作为输入和输出
        setup.inputDeviceName  = allDeviceNames[inputId - 1];
        setup.outputDeviceName = allDeviceNames[inputId - 1];
    }

    // 切换 ASIO 设备时，采样率/缓冲区跟随声卡驱动当前值
    const bool deviceChanged = (setup.inputDeviceName  != oldSetup.inputDeviceName)
                            || (setup.outputDeviceName != oldSetup.outputDeviceName);

    if (deviceChanged)
    {
        setup.sampleRate = 0;
        setup.bufferSize = 0;
    }

    auto error = applyDeviceSetup (setup);

    if (error.isNotEmpty())
    {
        juce::AlertWindow::showMessageBoxAsync (juce::AlertWindow::WarningIcon,
                                                TRANS ("音频设备错误"),
                                                error);
    }

    notifyAudioSettingsChanged();
}

//==============================================================================
void SettingsComponent::openAsioControlPanel()
{
    auto* device = deviceManager.getCurrentAudioDevice();

    if (device == nullptr)
    {
        juce::AlertWindow::showMessageBoxAsync (juce::AlertWindow::WarningIcon,
                                                TRANS ("ASIO 控制面板"),
                                                TRANS ("当前没有已打开的 ASIO 设备。"));
        return;
    }

    if (! device->hasControlPanel())
    {
        juce::AlertWindow::showMessageBoxAsync (juce::AlertWindow::WarningIcon,
                                                TRANS ("ASIO 控制面板"),
                                                TRANS ("当前设备不提供控制面板。"));
        return;
    }

    device->showControlPanel();

    // 控制面板关闭后重新同步（采样率/缓冲区等以驱动为准）
    updateUIFromSetup();
}

//==============================================================================
void SettingsComponent::updateUIFromSetup()
{
    updatingUI = true;

    // 同步 Driver 选择
    auto currentTypeName = deviceManager.getCurrentAudioDeviceType();
    auto& types = deviceManager.getAvailableDeviceTypes();

    for (int i = 0; i < types.size(); ++i)
    {
        if (types[i]->getTypeName() == currentTypeName)
        {
            driverComboBox.setSelectedId (i + 1, juce::dontSendNotification);
            break;
        }
    }

    // 重新枚举当前类型的设备
    refreshDeviceLists();

    const bool asio = isAsioMode();

    inputDeviceLabel.setText (asio ? TRANS ("ASIO 设备") : TRANS ("输入设备"),
                              juce::dontSendNotification);
    outputDeviceLabel.setText (TRANS ("输出设备"), juce::dontSendNotification);

    inputDeviceComboBox.setVisible (true);
    outputDeviceComboBox.setVisible (! asio);
    outputDeviceLabel.setVisible (! asio);
    asioControlPanelButton.setVisible (asio);

    // 同步输入/输出下拉框
    auto setup = deviceManager.getAudioDeviceSetup();

    const auto inputIdx = findDeviceIndex (setup.inputDeviceName);
    if (inputIdx >= 0)
        inputDeviceComboBox.setSelectedId (inputIdx + 1, juce::dontSendNotification);

    if (! asio)
    {
        const auto outputIdx = findDeviceIndex (setup.outputDeviceName);
        if (outputIdx >= 0)
            outputDeviceComboBox.setSelectedId (outputIdx + 1, juce::dontSendNotification);
    }

    refreshBufferSizeList();

    // 模式切换后需要重新布局，确保 ASIO 控制面板按钮获得正确 bounds
    resized();

    updatingUI = false;
}

//==============================================================================
void SettingsComponent::notifyAudioSettingsChanged()
{
    listeners.call ([] (Listener& l) { l.audioSettingsChanged(); });
}

//==============================================================================
void SettingsComponent::notifyPreferencesChanged()
{
    listeners.call ([] (Listener& l) { l.preferencesChanged(); });
}

//==============================================================================
juce::AudioIODeviceType* SettingsComponent::getCurrentDeviceType() const
{
    auto& types = deviceManager.getAvailableDeviceTypes();
    auto currentName = deviceManager.getCurrentAudioDeviceType();

    for (auto* type : types)
    {
        if (type->getTypeName() == currentName)
            return type;
    }

    return types.isEmpty() ? nullptr : types[0];
}

//==============================================================================
bool SettingsComponent::isAsioMode() const
{
    return deviceManager.getCurrentAudioDeviceType().equalsIgnoreCase ("ASIO");
}

//==============================================================================
int SettingsComponent::findDeviceIndex (const juce::String& deviceName) const
{
    return allDeviceNames.indexOf (deviceName);
}

//==============================================================================
juce::String SettingsComponent::getDisplayNameForDevice (int index) const
{
    if (! juce::isPositiveAndBelow (index, allDeviceNames.size()))
        return {};

    auto name = allDeviceNames[index];
    auto isIn = deviceIsInput[index];
    auto isOut = deviceIsOutput[index];

    juce::String tag;
    if (isIn && isOut)
        tag = TRANS ("输入+输出");
    else if (isIn)
        tag = TRANS ("输入");
    else if (isOut)
        tag = TRANS ("输出");
    else
        tag = "-";

    return name + " (" + tag + ")";
}

//==============================================================================
void SettingsComponent::shortcutsSettingsApplied()
{
    notifyShortcutsChanged();
}

//==============================================================================
void SettingsComponent::shortcutsSettingsCancelled()
{
}

//==============================================================================
void SettingsComponent::notifyShortcutsChanged()
{
    listeners.call ([] (Listener& l) { l.shortcutsChanged(); });
}

//==============================================================================
// 蓝牙页面
//==============================================================================
void SettingsComponent::setupBluetoothPage()
{
    // 标题
    bluetoothTitleLabel.setText (juce::String::fromUTF8 ("\xf0\x9f\x8e\xa7 ") + TRANS ("蓝牙音频接收"),
                                 juce::dontSendNotification);
    bluetoothTitleLabel.setFont (juce::FontOptions (17.0f, juce::Font::bold));
    bluetoothTitleLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getTextColour());
    bluetoothPage.addAndMakeVisible (bluetoothTitleLabel);

    // 描述
    juce::String desc;
    if (! bluetoothManager.isSupported())
    {
        desc = TRANS ("当前系统未编译蓝牙音频支持（缺少 C++/WinRT 头文件）。");
    }
    else if (! bluetoothManager.isBluetoothAvailable())
    {
        desc = TRANS ("未检测到蓝牙适配器。请检查电脑是否有蓝牙硬件并安装了驱动。");
    }
    else
    {
        desc = TRANS ("选择一台已配对的蓝牙设备并开启接收，MiniMixer 将把手机发来的蓝牙音频送入轨道输入源。");
    }
    bluetoothDescLabel.setText (desc, juce::dontSendNotification);
    bluetoothDescLabel.setColour (juce::Label::textColourId,
                                  MixerLookAndFeel::getTextColour().withAlpha (0.6f));
    bluetoothDescLabel.setJustificationType (juce::Justification::left);
    bluetoothPage.addAndMakeVisible (bluetoothDescLabel);

    // 刷新按钮
    bluetoothRefreshButton.setButtonText (TRANS ("刷新设备列表"));
    bluetoothRefreshButton.setLookAndFeel (&getLookAndFeel());
    bluetoothRefreshButton.setColour (juce::TextButton::buttonColourId, MixerLookAndFeel::getSurfaceColour());
    bluetoothRefreshButton.setColour (juce::TextButton::textColourOffId, MixerLookAndFeel::getTextColour());
    bluetoothRefreshButton.addListener (this);
    bluetoothPage.addAndMakeVisible (bluetoothRefreshButton);

    // 打开系统设置按钮
    bluetoothOpenSystemSettingsButton.setButtonText (TRANS ("打开 Windows 蓝牙设置"));
    bluetoothOpenSystemSettingsButton.setLookAndFeel (&getLookAndFeel());
    bluetoothOpenSystemSettingsButton.setColour (juce::TextButton::buttonColourId, MixerLookAndFeel::getSurfaceColour());
    bluetoothOpenSystemSettingsButton.setColour (juce::TextButton::textColourOffId, MixerLookAndFeel::getTextColour());
    bluetoothOpenSystemSettingsButton.addListener (this);
    bluetoothPage.addAndMakeVisible (bluetoothOpenSystemSettingsButton);

    // 状态标签
    bluetoothStatusLabel.setColour (juce::Label::textColourId,
                                    juce::Colours::orange);
    bluetoothStatusLabel.setJustificationType (juce::Justification::left);
    bluetoothPage.addAndMakeVisible (bluetoothStatusLabel);
    updateBluetoothStatusLabel();

    // 设备列表
    bluetoothDeviceList.setLookAndFeel (&getLookAndFeel());
    bluetoothDeviceList.setModel (this);
    bluetoothDeviceList.setRowHeight (36);
    bluetoothDeviceList.setOutlineThickness (0);
    bluetoothDeviceList.selectRow (-1);
    bluetoothPage.addAndMakeVisible (bluetoothDeviceList);

    // 初始刷新
    if (bluetoothManager.isSupported())
    {
        bluetoothManager.refreshDevices();
        refreshBluetoothDeviceList();
    }
}

void SettingsComponent::refreshBluetoothDeviceList()
{
    bluetoothDeviceList.updateContent();
}

void SettingsComponent::updateBluetoothStatusLabel()
{
    if (! bluetoothManager.isSupported())
    {
        bluetoothStatusLabel.setText (TRANS ("未编译蓝牙支持"), juce::dontSendNotification);
        bluetoothStatusLabel.setColour (juce::Label::textColourId, juce::Colours::red);
        return;
    }

    auto activeId = bluetoothManager.getActiveDeviceId();
    if (activeId.isNotEmpty())
    {
        auto state = bluetoothManager.getState (activeId);
        juce::String stateText;
        juce::Colour stateColour;

        switch (state)
        {
            case BluetoothConnectionState::enabledWaiting:
                stateText = TRANS ("等待连接中 — 请用手机发起蓝牙音频连接");
                stateColour = juce::Colours::orange;
                break;
            case BluetoothConnectionState::opened:
                stateText = TRANS ("正在接收蓝牙音频 ✓");
                stateColour = juce::Colours::green;
                break;
            case BluetoothConnectionState::error:
                stateText = TRANS ("连接出错，请重试");
                stateColour = juce::Colours::red;
                break;
            default:
                stateText = TRANS ("已断开");
                stateColour = MixerLookAndFeel::getTextColour().withAlpha (0.6f);
                break;
        }
        bluetoothStatusLabel.setText (stateText, juce::dontSendNotification);
        bluetoothStatusLabel.setColour (juce::Label::textColourId, stateColour);
    }
    else
    {
        bluetoothStatusLabel.setText (TRANS ("点击下方设备名开启蓝牙音频接收"), juce::dontSendNotification);
        bluetoothStatusLabel.setColour (juce::Label::textColourId,
                                        MixerLookAndFeel::getTextColour().withAlpha (0.6f));
    }
}

//==============================================================================
// BluetoothAudioManager::Listener
//==============================================================================
void SettingsComponent::bluetoothDevicesChanged()
{
    juce::MessageManager::callAsync ([this]
    {
        refreshBluetoothDeviceList();
    });
}

void SettingsComponent::bluetoothConnectionStateChanged (const juce::String&, BluetoothConnectionState)
{
    juce::MessageManager::callAsync ([this]
    {
        updateBluetoothStatusLabel();
        bluetoothDeviceList.repaint();
    });
}

void SettingsComponent::bluetoothErrorOccurred (const juce::String& message)
{
    juce::MessageManager::callAsync ([this, message]
    {
        bluetoothStatusLabel.setText (message, juce::dontSendNotification);
        bluetoothStatusLabel.setColour (juce::Label::textColourId, juce::Colours::red);
    });
}

//==============================================================================
// 蓝牙 ListBoxModel
//==============================================================================
int SettingsComponent::getNumRows()
{
    return bluetoothManager.getPairedDevices().size();
}

void SettingsComponent::paintListBoxItem (int rowNumber, juce::Graphics& g,
                                            int width, int height, bool /*rowIsSelected*/)
{
    auto devices = bluetoothManager.getPairedDevices();
    if (! juce::isPositiveAndBelow (rowNumber, devices.size()))
        return;

    const auto& dev = devices[rowNumber];
    auto state = bluetoothManager.getState (dev.id);
    bool isActive = bluetoothManager.getActiveDeviceId() == dev.id;

    // 激活设备行背景色
    if (isActive)
    {
        g.fillAll (MixerLookAndFeel::getAccentColour().withAlpha (0.2f));
    }
    else
    {
        g.fillAll (MixerLookAndFeel::getSurfaceColour().interpolatedWith (
                       MixerLookAndFeel::getBackgroundColour(), 0.4f));
    }

    // 设备名
    auto textColour = isActive ? juce::Colours::white : MixerLookAndFeel::getTextColour();
    g.setColour (textColour);
    g.setFont (juce::FontOptions (14.0f));
    g.drawText (dev.name, 12, 2, width - 160, height - 4, juce::Justification::centredLeft);

    // 右侧状态文字 + 点击提示
    juce::String status;
    juce::Colour statusColour = textColour;

    if (isActive)
    {
        switch (state)
        {
            case BluetoothConnectionState::enabledWaiting:
                status = TRANS ("等待连接中");
                statusColour = juce::Colours::yellow;
                break;
            case BluetoothConnectionState::opened:
                status = TRANS ("正在接收 ✓");
                statusColour = juce::Colours::green;
                break;
            case BluetoothConnectionState::error:
                status = TRANS ("出错");
                statusColour = juce::Colours::red;
                break;
            default:
                status = TRANS ("点击关闭");
                statusColour = juce::Colours::orange;
                break;
        }
    }
    else
    {
        status = TRANS ("点击开启接收");
        statusColour = MixerLookAndFeel::getTextColour().withAlpha (0.6f);
    }

    g.setColour (statusColour);
    g.setFont (juce::FontOptions (12.0f));
    g.drawText (status, width - 150, 2, 138, height - 4, juce::Justification::centredRight);

    // 分割线
    g.setColour (MixerLookAndFeel::getAccentColour().withAlpha (0.15f));
    g.drawLine (0, height - 0.5f, width, height - 0.5f);
}

void SettingsComponent::listBoxItemClicked (int row, const juce::MouseEvent&)
{
    auto devices = bluetoothManager.getPairedDevices();
    if (! juce::isPositiveAndBelow (row, devices.size()))
        return;

    const auto& dev = devices[row];

    if (bluetoothManager.getActiveDeviceId() == dev.id)
    {
        // 已激活则关闭
        bluetoothManager.stopListeningTo (dev.id);
    }
    else
    {
        // 开启（自动关掉之前的连接）
        bluetoothManager.startListeningTo (dev.id);
    }
}

} // namespace minimixer
