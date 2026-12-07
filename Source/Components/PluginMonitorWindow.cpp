#include "PluginMonitorWindow.h"
#include "../LookAndFeel/MixerLookAndFeel.h"

#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
 #include <commctrl.h>
 #include <dwmapi.h>
#endif

namespace minimixer
{
namespace
{

struct MonitorColumns
{
    juce::Rectangle<int> enabled;
    juce::Rectangle<int> track;
    juce::Rectangle<int> plugin;
    juce::Rectangle<int> cpu;
    juce::Rectangle<int> latency;
};

MonitorColumns getMonitorColumns (juce::Rectangle<int> bounds)
{
    MonitorColumns columns;
    columns.enabled = bounds.removeFromLeft (52);
    columns.track = bounds.removeFromLeft (132);
    columns.latency = bounds.removeFromRight (88);
    columns.cpu = bounds.removeFromRight (86);
    columns.plugin = bounds;
    return columns;
}

juce::String samplesToMilliseconds (int samples, double sampleRate)
{
    if (sampleRate <= 0.0)
        return "--";

    return juce::String (static_cast<double> (samples) * 1000.0 / sampleRate, 2) + " ms";
}

#if JUCE_WINDOWS
constexpr UINT_PTR monitorBackgroundSubclassId = 0x4D4F4E31;

struct NativeBackgroundState
{
    HBRUSH brush = nullptr;
};

LRESULT CALLBACK monitorBackgroundSubclassProc (HWND hwnd, UINT message, WPARAM wParam,
                                                 LPARAM lParam, UINT_PTR, DWORD_PTR refData)
{
    auto* state = reinterpret_cast<NativeBackgroundState*> (refData);

    if (state == nullptr)
        return ::DefSubclassProc (hwnd, message, wParam, lParam);

    auto fillClientArea = [&] (HDC dc)
    {
        if (dc == nullptr || state->brush == nullptr)
            return;

        RECT client {};
        ::GetClientRect (hwnd, &client);
        ::FillRect (dc, &client, state->brush);
    };

    if (message == WM_ERASEBKGND)
    {
        // 接管系统擦底，保证任何尚未由 JUCE 绘制的像素也使用界面背景色。
        fillClientArea (reinterpret_cast<HDC> (wParam));
        return 1;
    }

    if (message == WM_SIZE && wParam != SIZE_MINIMIZED)
    {
        // 缩小时先填充旧区域，扩大时也先填充新暴露区域；随后 JUCE 的
        // resized() 会同步绘制完整内容，不再闪现系统默认白色。
        auto dc = ::GetDC (hwnd);
        fillClientArea (dc);
        ::ReleaseDC (hwnd, dc);
    }

    if (message == WM_NCDESTROY)
    {
        ::RemoveWindowSubclass (hwnd, &monitorBackgroundSubclassProc,
                                monitorBackgroundSubclassId);
        const auto result = ::DefSubclassProc (hwnd, message, wParam, lParam);

        if (state->brush != nullptr)
            ::DeleteObject (state->brush);

        delete state;
        return result;
    }

    return ::DefSubclassProc (hwnd, message, wParam, lParam);
}

void installNativeBackground (HWND hwnd)
{
    DWORD_PTR existingState = 0;

    if (::GetWindowSubclass (hwnd, &monitorBackgroundSubclassProc,
                             monitorBackgroundSubclassId, &existingState) != FALSE)
        return;

    const auto colour = MixerLookAndFeel::getBackgroundColour();
    auto* state = new NativeBackgroundState {
        ::CreateSolidBrush (RGB (colour.getRed(), colour.getGreen(), colour.getBlue()))
    };

    if (::SetWindowSubclass (hwnd, &monitorBackgroundSubclassProc,
                             monitorBackgroundSubclassId,
                             reinterpret_cast<DWORD_PTR> (state)) == FALSE)
    {
        if (state->brush != nullptr)
            ::DeleteObject (state->brush);

        delete state;
        return;
    }

    // 立即用原生 GDI 填一遍，覆盖创建窗口后到首次 JUCE 绘制之间的底色。
    auto dc = ::GetDC (hwnd);
    RECT client {};
    ::GetClientRect (hwnd, &client);
    ::FillRect (dc, &client, state->brush);
    ::ReleaseDC (hwnd, dc);
}
#endif

void applyBorderlessNativeWindow (juce::TopLevelWindow& window)
{
   #if JUCE_WINDOWS
    auto* peer = window.getPeer();

    if (peer == nullptr)
        return;

    auto hwnd = static_cast<HWND> (peer->getNativeHandle());

    if (hwnd == nullptr)
        return;

    // 原生非客户区会在缩放时露出白边，因此保持禁用；阴影由独立的
    // JUCE DropShadower 透明窗口绘制，不经过 DWM 窗口框架。
    const DWMNCRENDERINGPOLICY policy = DWMNCRP_DISABLED;
    ::DwmSetWindowAttribute (hwnd, DWMWA_NCRENDERING_POLICY, &policy, sizeof (policy));

    const MARGINS noFrameMargins { 0, 0, 0, 0 };
    ::DwmExtendFrameIntoClientArea (hwnd, &noFrameMargins);

    ::SetWindowPos (hwnd, nullptr, 0, 0, 0, 0,
                    SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOMOVE
                        | SWP_NOSIZE | SWP_NOZORDER);
    installNativeBackground (hwnd);
   #else
    juce::ignoreUnused (window);
   #endif
}

} // namespace

void applyMiniMixerBorderlessWindow (juce::TopLevelWindow& window)
{
    applyBorderlessNativeWindow (window);
}

class PluginMonitorContent::CloseButton  : public juce::Button
{
public:
    CloseButton() : juce::Button ("closePluginMonitor")
    {
        setTooltip (TRANS ("关闭"));
    }

    void paintButton (juce::Graphics& g, bool highlighted, bool down) override
    {
        auto bounds = getLocalBounds().toFloat().reduced (3.0f);
        g.setColour (down ? MixerLookAndFeel::getAccentColour()
                          : highlighted ? MixerLookAndFeel::getElevatedColour().brighter (0.08f)
                                        : juce::Colours::transparentBlack);
        g.fillRoundedRectangle (bounds, 4.0f);

        g.setColour (MixerLookAndFeel::getTextColour());
        const auto centre = bounds.getCentre();
        constexpr float extent = 5.0f;
        g.drawLine (centre.x - extent, centre.y - extent,
                    centre.x + extent, centre.y + extent, 1.4f);
        g.drawLine (centre.x + extent, centre.y - extent,
                    centre.x - extent, centre.y + extent, 1.4f);
    }
};

class PluginMonitorContent::Row  : public juce::Component
{
public:
    Row()
    {
        enabledButton.setTooltip (TRANS ("启用 / 旁通插件"));
        enabledButton.onClick = [this]
        {
            if (onBypassChanged != nullptr)
                onBypassChanged (entry.trackIndex, entry.slotIndex,
                                 ! enabledButton.getToggleState());
        };
        addAndMakeVisible (enabledButton);
    }

    void setEntry (const PluginMonitorEntry& newEntry, double newSampleRate)
    {
        entry = newEntry;
        sampleRate = newSampleRate;
        enabledButton.setToggleState (! entry.bypassed, juce::dontSendNotification);
        repaint();
    }

    std::function<void (int, int, bool)> onBypassChanged;

    void resized() override
    {
        auto columns = getMonitorColumns (getLocalBounds());
        enabledButton.setBounds (columns.enabled.withSizeKeepingCentre (28, 24));
    }

    void paint (juce::Graphics& g) override
    {
        if (isMouseOver())
        {
            g.setColour (MixerLookAndFeel::getElevatedColour().withAlpha (0.45f));
            g.fillRect (getLocalBounds());
        }

        g.setColour (MixerLookAndFeel::getBorderColour().withAlpha (0.45f));
        g.drawHorizontalLine (getHeight() - 1, 0.0f, static_cast<float> (getWidth()));

        const auto columns = getMonitorColumns (getLocalBounds().reduced (2, 0));
        const auto textColour = MixerLookAndFeel::getTextColour()
                                    .withAlpha (entry.bypassed ? 0.55f : 1.0f);
        g.setColour (textColour);
        g.setFont (juce::Font (juce::FontOptions (13.0f)));

        auto drawText = [&g] (const juce::String& text, juce::Rectangle<int> area,
                              juce::Justification justification = juce::Justification::centredLeft)
        {
            g.drawFittedText (text, area.reduced (6, 0), justification, 1);
        };

        drawText (entry.trackName, columns.track);
        drawText (entry.pluginName, columns.plugin);
        drawText (juce::String (entry.cpuPercent, 1) + "%", columns.cpu,
                  juce::Justification::centredRight);
        drawText (samplesToMilliseconds (entry.latencySamples, sampleRate), columns.latency,
                  juce::Justification::centredRight);
    }

private:
    PluginMonitorEntry entry;
    double sampleRate = 44100.0;
    juce::ToggleButton enabledButton;
};

PluginMonitorContent::PluginMonitorContent()
{
    setOpaque (true);
    setTooltip (TRANS ("CPU：插件处理耗时占音频块时长的百分比；总延迟 = 输入缓冲 + 最长激活效果链 + 输出缓冲"));

    closeButton = std::make_unique<CloseButton>();
    closeButton->onClick = [this]
    {
        if (onCloseRequested != nullptr)
            onCloseRequested();
    };
    addAndMakeVisible (*closeButton);

    viewport.setViewedComponent (&rowContainer, false);
    viewport.setScrollBarsShown (true, false);
    addAndMakeVisible (viewport);

    emptyLabel.setText (TRANS ("尚未在轨道上加载插件"), juce::dontSendNotification);
    emptyLabel.setJustificationType (juce::Justification::centred);
    emptyLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getMutedTextColour());
    emptyLabel.setFont (juce::Font (juce::FontOptions (14.0f)));
    emptyLabel.setInterceptsMouseClicks (false, false);
    addAndMakeVisible (emptyLabel);

    startTimer (500);
}

PluginMonitorContent::~PluginMonitorContent()
{
    stopTimer();
}

void PluginMonitorContent::refreshNow()
{
    timerCallback();
}

void PluginMonitorContent::installWindowResizer()
{
    auto* window = dynamic_cast<juce::ResizableWindow*> (getTopLevelComponent());

    if (window == nullptr)
        return;

    resizeBorder = std::make_unique<juce::ResizableBorderComponent> (window, window->getConstrainer());
    addAndMakeVisible (*resizeBorder);
    resizeBorder->setAlwaysOnTop (true);
    resizeBorder->setBounds (getLocalBounds());
}

void PluginMonitorContent::timerCallback()
{
    auto snapshot = onRefreshRequested != nullptr ? onRefreshRequested()
                                                  : PluginMonitorSnapshot {};
    entries = std::move (snapshot.entries);
    sampleRate = snapshot.sampleRate;
    deviceLatencySamples = snapshot.deviceLatencySamples;
    inputLatencySamples = snapshot.inputLatencySamples;
    activeChainLatencySamples = snapshot.maxActiveChainLatencySamples;

    totalCpuPercent = 0.0;

    for (const auto& entry : entries)
        totalCpuPercent += entry.cpuPercent;

    syncRows();
    repaint();
}

void PluginMonitorContent::syncRows()
{
    bool sameRows = rows.size() == entries.size();

    if (sameRows)
    {
        for (size_t i = 0; i < rows.size(); ++i)
        {
            if (static_cast<int> (rows[i]->getProperties() ["trackIndex"]) != entries[i].trackIndex
                || static_cast<int> (rows[i]->getProperties() ["slotIndex"]) != entries[i].slotIndex)
            {
                sameRows = false;
                break;
            }
        }
    }

    if (! sameRows)
    {
        rows.clear();

        for (const auto& entry : entries)
        {
            auto row = std::make_unique<Row>();
            row->getProperties().set ("trackIndex", entry.trackIndex);
            row->getProperties().set ("slotIndex", entry.slotIndex);
            row->onBypassChanged = onBypassChanged;
            rowContainer.addAndMakeVisible (*row);
            rows.push_back (std::move (row));
        }
    }
    else
    {
        for (auto& row : rows)
            row->onBypassChanged = onBypassChanged;
    }

    for (size_t i = 0; i < rows.size(); ++i)
        rows[i]->setEntry (entries[i], sampleRate);

    emptyLabel.setVisible (entries.empty());
    layoutRows();
}

void PluginMonitorContent::layoutRows()
{
    const auto width = juce::jmax (1, viewport.getMaximumVisibleWidth());
    const auto height = juce::jmax (1, static_cast<int> (entries.size()) * rowHeight);
    rowContainer.setSize (width, height);

    for (size_t i = 0; i < rows.size(); ++i)
        rows[i]->setBounds (0, static_cast<int> (i) * rowHeight, width, rowHeight);
}

void PluginMonitorContent::paint (juce::Graphics& g)
{
    g.fillAll (MixerLookAndFeel::getBackgroundColour());

    auto titleArea = getLocalBounds().removeFromTop (titleHeight);
    g.setColour (MixerLookAndFeel::getSurfaceColour());
    g.fillRect (titleArea);
    g.setColour (MixerLookAndFeel::getBorderColour());
    g.drawHorizontalLine (titleHeight - 1, 0.0f, static_cast<float> (getWidth()));

    g.setColour (MixerLookAndFeel::getTextColour());
    g.setFont (juce::Font (juce::FontOptions (15.0f)));
    g.drawText (TRANS ("插件监视器"), titleArea.reduced (14, 0),
                juce::Justification::centredLeft, false);

    g.setColour (MixerLookAndFeel::getElevatedColour());
    g.fillRect (columnHeaderArea);
    g.setColour (MixerLookAndFeel::getMutedTextColour());
    g.setFont (juce::Font (juce::FontOptions (12.0f)));

    const auto columns = getMonitorColumns (columnHeaderArea.reduced (2, 0));
    g.drawText (TRANS ("开关"), columns.enabled, juce::Justification::centred, false);
    g.drawText (TRANS ("加载轨道"), columns.track.reduced (6, 0), juce::Justification::centredLeft, false);
    g.drawText (TRANS ("插件名"), columns.plugin.reduced (6, 0), juce::Justification::centredLeft, false);
    g.drawText (TRANS ("CPU"), columns.cpu.reduced (6, 0), juce::Justification::centredRight, false);
    g.drawText (TRANS ("延迟"), columns.latency.reduced (6, 0), juce::Justification::centredRight, false);

    g.setColour (MixerLookAndFeel::getSurfaceColour());
    g.fillRect (footerArea);
    g.setColour (MixerLookAndFeel::getBorderColour());
    const auto footerTop = footerArea.getY();
    g.drawHorizontalLine (footerTop, 0.0f, static_cast<float> (getWidth()));
    auto statsArea = footerArea;
    auto firstLine = statsArea.removeFromTop (footerHeight / 2).reduced (12, 0);
    auto secondLine = statsArea.reduced (12, 0);
    g.setFont (juce::Font (juce::FontOptions (13.0f)));
    g.setColour (MixerLookAndFeel::getTextColour());
    g.drawText (TRANS ("CPU 合计") + " " + juce::String (totalCpuPercent, 1) + "%",
                firstLine, juce::Justification::centredRight, false);
    g.drawText (TRANS ("输入") + " " + samplesToMilliseconds (inputLatencySamples, sampleRate)
                    + "    " + TRANS ("输出") + " "
                    + samplesToMilliseconds (deviceLatencySamples, sampleRate)
                    + "    " + TRANS ("链路(最大)") + " "
                    + samplesToMilliseconds (activeChainLatencySamples, sampleRate)
                    + "    " + TRANS ("总延迟") + " "
                    + samplesToMilliseconds (inputLatencySamples + deviceLatencySamples
                                                 + activeChainLatencySamples, sampleRate),
                secondLine, juce::Justification::centredRight, false);

    g.setColour (MixerLookAndFeel::getBorderColour());
    g.drawRect (getLocalBounds(), 1);
}

void PluginMonitorContent::resized()
{
    auto bounds = getLocalBounds();
    bounds.removeFromTop (titleHeight);
    closeButton->setBounds (getWidth() - 38, 5, 30, 26);

    footerArea = bounds.removeFromBottom (footerHeight);
    columnHeaderArea = bounds.removeFromTop (columnHeaderHeight);
    tableArea = bounds;
    viewport.setBounds (tableArea);
    emptyLabel.setBounds (tableArea);

    if (resizeBorder != nullptr)
        resizeBorder->setBounds (getLocalBounds());

    layoutRows();
}

void PluginMonitorContent::mouseDown (const juce::MouseEvent& event)
{
    if (event.eventComponent == this && event.y < titleHeight && ! event.mods.isPopupMenu())
    {
        draggingWindow = true;
        windowDragger.startDraggingComponent (getTopLevelComponent(), event);
    }
}

void PluginMonitorContent::mouseDrag (const juce::MouseEvent& event)
{
    if (draggingWindow)
        windowDragger.dragComponent (getTopLevelComponent(), event, nullptr);
}

void PluginMonitorContent::mouseUp (const juce::MouseEvent&)
{
    draggingWindow = false;
}

PluginMonitorWindow::PluginMonitorWindow()
    : juce::DocumentWindow (TRANS ("插件监视器"),
                            MixerLookAndFeel::getSurfaceColour(),
                            juce::DocumentWindow::closeButton)
{
    setUsingNativeTitleBar (false);
    setTitleBarHeight (0);
    setDropShadowEnabled (false);
    setResizable (false, false);
    setResizeLimits (760, 420, 1800, 1200);

    auto content = std::make_unique<PluginMonitorContent>();
    monitorContent = content.get();
    setContentOwned (content.release(), true);
    monitorContent->installWindowResizer();
    centreWithSize (960, 600);
    applyBorderlessNativeWindow (*this);

    softwareShadow = std::make_unique<juce::DropShadower> (
        juce::DropShadow (juce::Colours::black.withAlpha (0.55f), 18, { 0, 4 }));
    softwareShadow->setOwner (this);
}

void PluginMonitorWindow::visibilityChanged()
{
    juce::DocumentWindow::visibilityChanged();

    if (isVisible())
        applyBorderlessNativeWindow (*this);
}

void PluginMonitorWindow::resized()
{
    juce::DocumentWindow::resized();

    // 原生边缘缩放会连续产生新暴露的客户端区域。JUCE 默认把绘制延迟到
    // 下一次 VBlank，这期间边缘可能显示为白色，因此在尺寸变化后立即刷新。
    repaint();

    if (auto* peer = getPeer())
        peer->performAnyPendingRepaintsNow();
}

void PluginMonitorWindow::closeButtonPressed()
{
    if (onCloseRequested != nullptr)
        onCloseRequested();
}

} // namespace minimixer
