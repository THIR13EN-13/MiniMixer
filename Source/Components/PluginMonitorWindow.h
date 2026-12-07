#pragma once

#include <JuceHeader.h>
#include <functional>
#include <memory>
#include <vector>

namespace minimixer
{

/** 为主窗口和监视器应用统一的无边框样式及原生背景色。 */
void applyMiniMixerBorderlessWindow (juce::TopLevelWindow& window);

struct PluginMonitorEntry
{
    int trackIndex = -1;
    int slotIndex = -1;
    juce::String trackName;
    juce::String pluginName;
    bool bypassed = false;
    float cpuPercent = 0.0f;
    int latencySamples = 0;
};

struct PluginMonitorSnapshot
{
    std::vector<PluginMonitorEntry> entries;
    double sampleRate = 44100.0;
    int deviceLatencySamples = 0;          // 主设备输出缓冲延迟
    int inputLatencySamples = 0;           // 主设备输入缓冲延迟
    int maxActiveChainLatencySamples = 0;  // 主设备直接输出轨道中最长的激活效果链
};

class PluginMonitorContent  : public juce::Component,
                              public juce::SettableTooltipClient,
                              private juce::Timer
{
public:
    PluginMonitorContent();
    ~PluginMonitorContent() override;

    std::function<PluginMonitorSnapshot()> onRefreshRequested;
    std::function<void (int trackIndex, int slotIndex, bool shouldBypass)> onBypassChanged;
    std::function<void()> onCloseRequested;

    void refreshNow();
    void installWindowResizer();
    void paint (juce::Graphics& g) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent& event) override;
    void mouseDrag (const juce::MouseEvent& event) override;
    void mouseUp (const juce::MouseEvent& event) override;

private:
    class Row;
    class CloseButton;

    void timerCallback() override;
    void syncRows();
    void layoutRows();

    static constexpr int titleHeight = 36;
    static constexpr int columnHeaderHeight = 28;
    static constexpr int footerHeight = 66;
    static constexpr int rowHeight = 30;

    juce::Viewport viewport;
    juce::Component rowContainer;
    std::vector<std::unique_ptr<Row>> rows;
    std::unique_ptr<CloseButton> closeButton;
    std::unique_ptr<juce::ResizableBorderComponent> resizeBorder;
    juce::Label emptyLabel;

    std::vector<PluginMonitorEntry> entries;
    double sampleRate = 44100.0;
    int deviceLatencySamples = 0;
    int inputLatencySamples = 0;
    double totalCpuPercent = 0.0;
    int activeChainLatencySamples = 0;

    juce::Rectangle<int> tableArea;
    juce::Rectangle<int> columnHeaderArea;
    juce::Rectangle<int> footerArea;
    juce::ComponentDragger windowDragger;
    bool draggingWindow = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginMonitorContent)
};

/** 自绘无标题栏的独立插件监视器窗口，关闭时由主界面隐藏。 */
class PluginMonitorWindow  : public juce::DocumentWindow
{
public:
    PluginMonitorWindow();
    ~PluginMonitorWindow() override = default;

    PluginMonitorContent& getMonitorContent() const noexcept { return *monitorContent; }
    void closeButtonPressed() override;
    void visibilityChanged() override;
    void resized() override;
    juce::BorderSize<int> getContentComponentBorder() const override { return {}; }

    std::function<void()> onCloseRequested;

private:
    PluginMonitorContent* monitorContent = nullptr;
    std::unique_ptr<juce::DropShadower> softwareShadow;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginMonitorWindow)
};

} // namespace minimixer
