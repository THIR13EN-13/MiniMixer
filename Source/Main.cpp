/*
  ==============================================================================

    This file contains the basic startup code for a JUCE application.

  ==============================================================================
*/

#include <JuceHeader.h>
#include <atomic>
#include <memory>
#include <typeinfo>
#include "MainComponent.h"
#include "Components/PluginMonitorWindow.h"
#include "Settings/AppSettings.h"
#include "Settings/VirtualAudioDriver.h"
#include "AsioVadPro/AsioVadPro.h"
#include "LookAndFeel/MixerLookAndFeel.h"

#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
 #include <commctrl.h>
 #include <dwmapi.h>
 #include <tlhelp32.h>
 #include <dbghelp.h>
 #pragma comment (lib, "dbghelp.lib")

 // MiniDump 崩溃处理器——把崩溃栈写到 exe 同级目录
 LONG WINAPI exceptionHandler (EXCEPTION_POINTERS* pException)
 {
     wchar_t path[MAX_PATH];
     GetModuleFileNameW (nullptr, path, MAX_PATH);
     wchar_t* slash = wcsrchr (path, L'\\');
     if (slash) wcscpy (slash + 1, L"crash.mdmp");

     HANDLE hFile = CreateFileW (path, GENERIC_WRITE, 0, nullptr,
                                 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
     if (hFile != INVALID_HANDLE_VALUE)
     {
         MINIDUMP_EXCEPTION_INFORMATION mei;
         mei.ThreadId          = GetCurrentThreadId();
         mei.ExceptionPointers = pException;
         mei.ClientPointers     = FALSE;
         MiniDumpWriteDump (GetCurrentProcess(), GetCurrentProcessId(), hFile,
                            MiniDumpWithDataSegs, &mei, nullptr, nullptr);
         CloseHandle (hFile);
     }
     return EXCEPTION_EXECUTE_HANDLER;
 }
#endif

using minimixer::MainComponent;

namespace
{
// 修复「窗口内容仍在刷新、但完全无法交互」的输入队列自愈逻辑。
namespace diag
{
    /** 收到系统配色 / 主题消息时置位，让输入队列守护立即解挂一次。 */
    std::atomic<bool> detachRequested { false };

   #if JUCE_WINDOWS
    /** 把 UI 线程的输入队列从本进程其它线程上解挂。

        JUCE 的 threadEntryProc 每创建一个 Thread 都会 AttachThreadInput 把新线程的
        输入队列挂到消息线程（UI 线程）上，而且之后从不摘除，于是 UI 线程和音频线程、
        计时线程等共用同一条输入队列。改系统标题栏颜色之后，这条共享队列会进入
        「鼠标消息进得来、却永远不派发」的状态：界面照常刷新，整个窗口却完全点不动，
        重建 HWND 也没有任何作用。解挂这条队列之后输入立刻恢复。
    */
    void detachOwnInputQueues()
    {
        const auto uiTid = GetCurrentThreadId();
        const auto pid = GetCurrentProcessId();

        HANDLE snapshot = CreateToolhelp32Snapshot (TH32CS_SNAPTHREAD, 0);

        if (snapshot == INVALID_HANDLE_VALUE)
            return;

        THREADENTRY32 entry {};
        entry.dwSize = sizeof (entry);

        if (Thread32First (snapshot, &entry) != FALSE)
        {
            do
            {
                // 已经没挂接的线程调用会直接失败，所以可以无脑全试一遍。
                if (entry.th32OwnerProcessID == pid && entry.th32ThreadID != uiTid)
                    AttachThreadInput (uiTid, entry.th32ThreadID, FALSE);
            }
            while (Thread32Next (snapshot, &entry) != FALSE);
        }

        CloseHandle (snapshot);
    }
   #endif
}

#if JUCE_WINDOWS
constexpr auto themeFilterProperty = L"MiniMixerThemeChangeFilter";

LRESULT CALLBACK themeChangeFilter (HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam,
                                    UINT_PTR subclassId, DWORD_PTR)
{
    switch (message)
    {
        // 本应用使用固定配色，完全不需要响应系统配色 / 标题栏颜色 / 主题变化。
        // 一旦交给 JUCE，它会刷新显示适配器并重建 vblank，Windows 上这会把
        // 坐标映射与界面刷新搞坏（界面仍在动，但整个窗口完全点不动、永不恢复）。
        case WM_SETTINGCHANGE:
        case WM_SYSCOLORCHANGE:
        case 0x031A:   // WM_THEMECHANGED
        case 0x0320:   // WM_DWMCOLORIZATIONCOLORCHANGED
            diag::detachRequested = true;
            return 0;

        case WM_NCDESTROY:
            RemoveWindowSubclass (hwnd, &themeChangeFilter, subclassId);
            RemovePropW (hwnd, themeFilterProperty);
            break;

        default:
            break;
    }

    const auto result = DefSubclassProc (hwnd, message, wParam, lParam);

    if (message == WM_NCHITTEST && static_cast<int> (result) != HTCLIENT)
    {
        const auto code = static_cast<int> (result);
        const POINT pt { static_cast<short> (LOWORD (lParam)), static_cast<short> (HIWORD (lParam)) };
        RECT windowRect {};

        // 光标明明在本窗口范围内，命中测试却回答「这里什么都没有」/「穿透」：
        // 系统将不会给本窗口投递任何鼠标消息，界面看起来正常但完全点不动。
        // 这种情况下强行按客户区处理。
        if ((code == HTNOWHERE || code == HTTRANSPARENT)
             && GetWindowRect (hwnd, &windowRect) != FALSE
             && PtInRect (&windowRect, pt) != FALSE)
            return HTCLIENT;
    }

    return result;
}
#endif
/** 忽略系统主题色变化，避免 JUCE 重新配置 vblank 显示线程后界面停止刷新。

    覆盖应用自己的所有顶层 peer 窗口（主窗口、对话框、弹出菜单、托盘图标等）。
*/
class SystemThemeGuard  : public juce::Timer
{
public:
    SystemThemeGuard() { startTimer (250); }

    void timerCallback() override
    {
       #if JUCE_WINDOWS
        auto& desktop = juce::Desktop::getInstance();

        for (int i = 0; i < desktop.getNumComponents(); ++i)
        {
            auto* component = desktop.getComponent (i);

            if (component == nullptr)
                continue;

            auto* peer = component->getPeer();

            if (peer == nullptr)
                continue;

            auto hwnd = static_cast<HWND> (peer->getNativeHandle());

            if (hwnd == nullptr || GetPropW (hwnd, themeFilterProperty) != nullptr)
                continue;

            if (SetPropW (hwnd, themeFilterProperty, reinterpret_cast<HANDLE> (1)) != FALSE)
                SetWindowSubclass (hwnd, &themeChangeFilter, 1, 0);
        }
       #endif
    }

    JUCE_DECLARE_NON_COPYABLE (SystemThemeGuard)
};

/** 让 UI 线程的输入队列始终保持独立（修复合集，见 diag::detachOwnInputQueues）。

    JUCE 每创建一个 Thread 都会把它的输入队列挂到 UI 线程的队列上且从不摘除。平时没
    问题，但系统标题栏配色一变，这条共享队列就会进入「鼠标消息进得来、却永远不派发」
    的状态：界面照常刷新，窗口却完全点不动，而且永远不恢复。收到系统配色消息时立即
    解挂一次，其余时间每 2 秒兜底一次；已经解挂的线程再调用会直接失败，开销极小。
*/
class InputQueueGuard  : public juce::Timer
{
public:
    InputQueueGuard()
    {
        ticksSincePass = ticksPerPass;
        startTimer (250);
    }

    void timerCallback() override
    {
       #if JUCE_WINDOWS
        const bool immediate = diag::detachRequested.exchange (false);

        if (! immediate && ++ticksSincePass < ticksPerPass)
            return;

        ticksSincePass = 0;

        diag::detachOwnInputQueues();
       #endif
    }

private:
    static constexpr int ticksPerPass = 8;   // 8 拍 × 250ms = 2 秒

    int ticksSincePass = 0;

    JUCE_DECLARE_NON_COPYABLE (InputQueueGuard)
};
} // anonymous namespace

//==============================================================================
class MiniMixerApplication  : public juce::JUCEApplication
{
public:
    MiniMixerApplication();
    ~MiniMixerApplication() override;

    const juce::String getApplicationName() override;
    const juce::String getApplicationVersion() override;
    bool moreThanOneInstanceAllowed() override;

    void initialise (const juce::String& commandLine) override;
    void shutdown() override;
    void systemRequestedQuit() override;
    void anotherInstanceStarted (const juce::String& commandLine) override;

    class MainWindow;

private:
    std::unique_ptr<MainWindow> mainWindow;
    std::unique_ptr<SystemThemeGuard> themeGuard;
    std::unique_ptr<InputQueueGuard> queueGuard;
};

//==============================================================================
class MiniMixerApplication::MainWindow  : public juce::DocumentWindow
{
public:
    class TrayIconComponent;

    MainWindow (juce::String name);
    ~MainWindow() override;

    void showAndBringToFront();
    void hideToTray();
    void toggleVisibility();
    void cleanupTray();
    void saveAllState();

    void closeButtonPressed() override;
    void minimiseButtonPressed() override;
    void visibilityChanged() override;
    void resized() override;
    juce::BorderSize<int> getContentComponentBorder() const override { return {}; }

    bool keyPressed (const juce::KeyPress& key) override;
    bool keyStateChanged (bool isKeyDown) override;

private:
    std::unique_ptr<TrayIconComponent> trayIcon;
    std::unique_ptr<juce::ResizableBorderComponent> resizeBorder;
    std::unique_ptr<juce::DropShadower> softwareShadow;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainWindow)
};

//==============================================================================
class MiniMixerApplication::MainWindow::TrayIconComponent : public juce::SystemTrayIconComponent
{
public:
    explicit TrayIconComponent (MainWindow& ownerWindow)
        : owner (ownerWindow)
    {
        setIconImage (createTrayIconImage(), {});
        setIconTooltip (TRANS ("MiniMixer"));
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu())
        {
            showTrayMenu();
        }
        else if (e.mods.isLeftButtonDown())
        {
            owner.toggleVisibility();
        }
    }

    void mouseDoubleClick (const juce::MouseEvent&) override
    {
        owner.showAndBringToFront();
    }

private:
    MainWindow& owner;

    void showTrayMenu()
    {
        juce::PopupMenu menu;
        auto isShowing = owner.isVisible();

        menu.addItem (1, isShowing ? TRANS ("隐藏 MiniMixer") : TRANS ("显示 MiniMixer"), true, false);
        menu.addSeparator();
        menu.addItem (2, TRANS ("退出"), true, false);

        auto safeThis = juce::Component::SafePointer<TrayIconComponent> (this);

        menu.showMenuAsync (juce::PopupMenu::Options(),
                            [safeThis] (int result)
        {
            if (safeThis == nullptr)
                return;

            if (result == 1)
                safeThis->owner.toggleVisibility();
            else if (result == 2)
                juce::JUCEApplication::getInstance()->systemRequestedQuit();
        });
    }

    static juce::Image createTrayIconImage()
    {
        auto loadProjectIcon = [] (const juce::File& file) -> juce::Image
        {
            if (file.existsAsFile())
            {
                auto img = juce::ImageFileFormat::loadFrom (file);

                if (img.isValid())
                    return img.rescaled (32, 32, juce::Graphics::highResamplingQuality);
            }

            return {};
        };

        auto exeDir = juce::File::getSpecialLocation (juce::File::currentExecutableFile)
                            .getParentDirectory();

        // 从可执行文件所在目录逐级向上查找项目 assets 目录
        for (auto dir = exeDir; dir.exists() && dir.getFullPathName().length() > 3; dir = dir.getParentDirectory())
        {
            auto img = loadProjectIcon (dir.getChildFile ("assets/minixer_06_warm_orange.png"));

            if (img.isValid())
                return img;
        }

        // 回退到当前工作目录
        if (auto img = loadProjectIcon (juce::File::getCurrentWorkingDirectory()
                                            .getChildFile ("assets/minixer_06_warm_orange.png"));
            img.isValid())
        {
            return img;
        }

        // 兜底：使用程序生成的圆形图标
        const int size = 32;
        juce::Image image (juce::Image::ARGB, size, size, true);
        juce::Graphics g (image);

        auto bounds = juce::Rectangle<float> (0.0f, 0.0f, static_cast<float> (size), static_cast<float> (size));
        g.setColour (minimixer::MixerLookAndFeel::getAccentColour());
        g.fillEllipse (bounds.reduced (2.0f));

        g.setColour (juce::Colour (0xFF121212));
        g.setFont (juce::Font (juce::FontOptions (18.0f)).boldened());
        g.drawText ("M", bounds, juce::Justification::centred, true);

        return image;
    }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TrayIconComponent)
};

//==============================================================================
MiniMixerApplication::MainWindow::MainWindow (juce::String name)
    : DocumentWindow (name,
                      juce::Desktop::getInstance().getDefaultLookAndFeel()
                                                  .findColour (juce::ResizableWindow::backgroundColourId),
                      DocumentWindow::closeButton),
      trayIcon (std::make_unique<TrayIconComponent> (*this))
{
    // 自绘标题栏（无系统标题栏）
    setUsingNativeTitleBar (false);
    setTitleBarHeight (0);
    setDropShadowEnabled (false);
    setContentOwned (new MainComponent(), true);

   #if JUCE_IOS || JUCE_ANDROID
    setFullScreen (true);
   #else
    setResizable (false, false);

    // 普通轨最小内容：上下边距 8 + 底部名称区间距 24 + 输入输出区 52
    // + 路由区间距 4 + 插件槽/发送行各 24 + 两条分隔条各 6 + 推子区 224。
    // 主界面再包含标题栏 34、状态栏 24 和轨道区上下边距 6。
    constexpr int minContentWidth = 360;
    constexpr int minTrackHeight = 8 + 24 + 52 + 4 + 24 + 6 + 24 + 6 + 224;
    constexpr int minContentHeight = 34 + 24 + 6 + minTrackHeight;
    auto* content = getContentComponent();
    const int chromeW = juce::jmax (0, getWidth() - content->getWidth());
    const int chromeH = juce::jmax (0, getHeight() - content->getHeight());
    getConstrainer()->setMinimumSize (minContentWidth + chromeW, minContentHeight + chromeH);

    {
        auto savedBounds = minimixer::AppSettings::getInstance().loadMainWindowBounds();

        if (savedBounds.isEmpty())
            centreWithSize (getWidth(), 800);
        else
            setBounds (savedBounds);
    }

    resizeBorder = std::make_unique<juce::ResizableBorderComponent> (this, getConstrainer());
    content->addAndMakeVisible (*resizeBorder);
    resizeBorder->setAlwaysOnTop (true);
    resizeBorder->setBounds (content->getLocalBounds());
    minimixer::applyMiniMixerBorderlessWindow (*this);

    softwareShadow = std::make_unique<juce::DropShadower> (
        juce::DropShadow (juce::Colours::black.withAlpha (0.55f), 18, { 0, 4 }));
    softwareShadow->setOwner (this);
   #endif

    auto& settings = minimixer::AppSettings::getInstance();
    const bool startHidden = settings.getStartMinimized() && settings.getMinimizeToTray();

    if (! startHidden)
        setVisible (true);

    if (settings.getStartMinimized() && ! settings.getMinimizeToTray())
        setMinimised (true);
}

MiniMixerApplication::MainWindow::~MainWindow()
{
    minimixer::AppSettings::getInstance().saveMainWindowBounds (getBounds());
}

void MiniMixerApplication::MainWindow::visibilityChanged()
{
    juce::DocumentWindow::visibilityChanged();

    if (isVisible())
        minimixer::applyMiniMixerBorderlessWindow (*this);
}

void MiniMixerApplication::MainWindow::resized()
{
    juce::DocumentWindow::resized();

    if (resizeBorder != nullptr)
        if (auto* content = getContentComponent())
            resizeBorder->setBounds (content->getLocalBounds());

    repaint();

    if (auto* peer = getPeer())
        peer->performAnyPendingRepaintsNow();
}

void MiniMixerApplication::MainWindow::cleanupTray()
{
    // JUCE SystemTrayIconComponent 析构会调 Shell_NotifyIcon(NIM_DELETE)
    // 这样即使进程被 TerminateProcess 强杀，托盘图标也会被正确移除
    trayIcon.reset();
}

void MiniMixerApplication::MainWindow::saveAllState()
{
    // 让 MainComponent 先把所有设置落盘，之后就可以安全 TerminateProcess 了
    // 注意：轨道布局不自动保存——只跟预设走（用户手动保存预设时才存）
    if (auto* mc = dynamic_cast<MainComponent*> (getContentComponent()))
    {
        mc->saveAudioDeviceStateToSettings();
    }
    // 保存窗口 bounds
    minimixer::AppSettings::getInstance().saveMainWindowBounds (getBounds());
}

void MiniMixerApplication::MainWindow::showAndBringToFront()
{
    setVisible (true);
    setMinimised (false);
    toFront (true);
}

void MiniMixerApplication::MainWindow::hideToTray()
{
    setVisible (false);
}

void MiniMixerApplication::MainWindow::toggleVisibility()
{
    if (isVisible())
        hideToTray();
    else
        showAndBringToFront();
}

void MiniMixerApplication::MainWindow::closeButtonPressed()
{
    if (minimixer::AppSettings::getInstance().getMinimizeToTray())
        hideToTray();
    else
        juce::JUCEApplication::getInstance()->systemRequestedQuit();
}

void MiniMixerApplication::MainWindow::minimiseButtonPressed()
{
    if (minimixer::AppSettings::getInstance().getMinimizeToTray())
        hideToTray();
    else
        juce::DocumentWindow::minimiseButtonPressed();
}

bool MiniMixerApplication::MainWindow::keyPressed (const juce::KeyPress& key)
{
    // JUCE 窗口获得焦点时会调用 component.grabKeyboardFocus()，使顶层窗口自身成为当前焦点。
    // 此时按键事件只派发到顶层窗口，无法到达 MainComponent，需要显式转发。
    // 注意：文本输入框获得焦点时不拦截，避免影响手动输入数值。
    auto* focused = juce::Component::getCurrentlyFocusedComponent();
    const bool editingText = focused != nullptr
                             && (dynamic_cast<juce::TextEditor*> (focused) != nullptr
                                 || focused->findParentComponentOfClass<juce::TextEditor>() != nullptr);

    if (! editingText)
    {
        if (auto* mainComponent = dynamic_cast<MainComponent*> (getContentComponent()))
            if (mainComponent->keyPressed (key, this))
                return true;
    }

    return juce::DocumentWindow::keyPressed (key);
}

bool MiniMixerApplication::MainWindow::keyStateChanged (bool isKeyDown)
{
    if (auto* mainComponent = dynamic_cast<MainComponent*> (getContentComponent()))
        if (mainComponent->keyStateChanged (isKeyDown, this))
            return true;

    return juce::DocumentWindow::keyStateChanged (isKeyDown);
}

//==============================================================================
MiniMixerApplication::MiniMixerApplication()
{
   #if JUCE_WINDOWS
    SetUnhandledExceptionFilter (exceptionHandler);
   #endif
}
MiniMixerApplication::~MiniMixerApplication() = default;

const juce::String MiniMixerApplication::getApplicationName()       { return "MiniMixer"; }
const juce::String MiniMixerApplication::getApplicationVersion()
{
   #if defined(MINIMIXER_VERSION_MAJOR) && defined(MINIMIXER_VERSION_MINOR) && defined(MINIMIXER_VERSION_PATCH)
    juce::String v = juce::String (MINIMIXER_VERSION_MAJOR) + "."
                   + juce::String (MINIMIXER_VERSION_MINOR) + "."
                   + juce::String (MINIMIXER_VERSION_PATCH);
   #else
    juce::String v = juce::String (ProjectInfo::versionString);
   #endif
   #ifdef NDEBUG
    v += " Release";
   #else
    v += " Debug";
   #endif
    return v;
}
bool MiniMixerApplication::moreThanOneInstanceAllowed()
{
   #if JUCE_WINDOWS
    // 驱动维护进程需要与正常 UI 实例并存，并且不会创建主窗口。
    return minimixer::isVirtualDriverMaintenanceCommandLine (juce::String (::GetCommandLineW()));
   #else
    return false;
   #endif
}

void MiniMixerApplication::initialise (const juce::String& commandLine)
{
   #if JUCE_WINDOWS
    if (minimixer::isVirtualDriverMaintenanceCommandLine (commandLine))
    {
        setApplicationReturnValue (minimixer::runVirtualDriverMaintenanceCommand (commandLine));
        quit();
        return;
    }
   #endif

    mainWindow.reset (new MainWindow (getApplicationName()));

    themeGuard = std::make_unique<SystemThemeGuard>();
    themeGuard->timerCallback();

    queueGuard = std::make_unique<InputQueueGuard>();
}

void MiniMixerApplication::shutdown()
{
    if (mainWindow != nullptr)
    {
        // 1. 先保存所有状态到 XML（必须在析构链崩溃之前！）
        mainWindow->saveAllState();

        // 2. 删托盘图标（避免幽灵图标残留）
        mainWindow->cleanupTray();

        // 3. 隐藏窗口给用户视觉反馈
        mainWindow->setVisible (false);
    }

    // 4. 快速终止进程，跳过所有析构链
    //    之前析构链里有崩溃（可能是 std::terminate / JUCE assertion / 未捕获 C++ 异常），
    //    MiniDump handler 也抓不到。进程退出时 OS 会清理一切（线程、COM、句柄、管道）。
    // 快速退出会跳过析构，必须先显式停止并分离虚拟音频驱动。
    minimixer::shutdownAsioVadProForProcessExit();
    ::TerminateProcess (::GetCurrentProcess(), static_cast<UINT> (getApplicationReturnValue()));
}

void MiniMixerApplication::systemRequestedQuit()
{
    quit();
}

void MiniMixerApplication::anotherInstanceStarted (const juce::String& commandLine)
{
    if (mainWindow != nullptr)
        mainWindow->showAndBringToFront();

    // 当前版本无命令行文件/参数处理逻辑，故忽略。
    // 若未来支持 preset 文件双击打开或 --preset=Name，可在此解析并转发。
    juce::ignoreUnused (commandLine);
}

//==============================================================================
START_JUCE_APPLICATION (MiniMixerApplication)
