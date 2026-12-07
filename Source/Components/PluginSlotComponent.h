#pragma once

#include <JuceHeader.h>
#include "../LookAndFeel/MixerLookAndFeel.h"

namespace minimixer
{

//==============================================================================
/** 插件槽位的“进行中”状态。

    槽位在加载/卸载等耗时操作期间进入对应状态：显示进度提示，
    并屏蔽加载/打开编辑器/拖拽等交互，避免出现
    “正在加载却还能再次点开加载”“正在卸载却还能操作”这类交互逻辑问题。
*/
enum class PluginSlotBusyState
{
    none,       /**< 空闲：正常显示空槽或插件名。 */
    loading,    /**< 正在加载插件：可通过右键菜单取消。 */
    removing    /**< 正在卸载插件：不可取消。 */
};

//==============================================================================
/** 插件槽位组件（参考 FL Studio 混音台机架风格）。

    整行即操作区，不再有左右按钮：
    - 文本：插件名（空槽显示 Empty，加载/卸载中显示进行中提示）
    - 插件启用（未旁通）时整行带背景色；关闭（旁通）时不画背景

    交互：
    - 解锁：左侧电源图标切换插件开关，双击插件名打开编辑器
    - 锁定：不显示电源图标，保持单击整行切换插件开关
    - 右键菜单：Load / Open editor / Replace / Bypass / Delete / Copy / Paste / Cancel loading
    - 拖拽：在槽位之间移动插件
    - 加载中：屏蔽上述交互，仅允许右键取消；卸载中：屏蔽全部交互
    - 槽位快捷键：按轨道分别配置旁通/长按切换
*/
class PluginSlotComponent  : public juce::Component
{
public:
    //==============================================================================
    class Listener
    {
    public:
        virtual ~Listener() = default;

        virtual void pluginSlotClicked (int slotIndex) = 0;
        virtual void pluginSlotReplaceRequested (int slotIndex) = 0;
        virtual void pluginSlotBypassToggled (int slotIndex, bool shouldBypass) = 0;
        virtual void pluginSlotDeleteRequested (int slotIndex) = 0;
        virtual void pluginSlotCopyRequested (int slotIndex) = 0;
        virtual void pluginSlotPasteRequested (int slotIndex) = 0;
        virtual void pluginSlotMoveRequested (int fromSlotIndex, int toSlotIndex) = 0;

        /** 加载中通过右键“Cancel loading”取消时调用。 */
        virtual void pluginSlotLoadCancelRequested (int slotIndex) = 0;

        /** 请求为支持侧链的插件选择侧链来源轨道。 */
        virtual void pluginSlotSidechainRequested (int slotIndex) = 0;

        /** 重命名插件槽后提交（newName 为空表示恢复插件原名）。 */
        virtual void pluginSlotRenameRequested (int slotIndex, const juce::String& newName) = 0;

    };

    //==============================================================================
    PluginSlotComponent (int slotIndex);
    ~PluginSlotComponent() override = default;

    //==============================================================================
    int getSlotIndex() const noexcept { return slotIndex; }

    int getPreferredHeightForWidth (int /*width*/) const noexcept { return 24; }
    int getPreferredHeight() const noexcept { return 24; }

    /** 设置槽位显示的插件信息。传入空字符串表示空槽位。 */
    void setPluginInfo (const juce::String& pluginName, bool isBypassed);

    /** 设置槽位的进行中状态（空闲 / 加载中 / 卸载中）。

        进入进行中状态时槽位会显示对应提示并屏蔽交互；加载中可通过右键菜单取消，
        卸载中不可取消。进行中期间槽位原有的插件信息仍会保留，
        供替换场景（旧插件继续工作到新插件就绪）使用。
    */
    void setPluginBusyState (PluginSlotBusyState newState, const juce::String& busyPluginName = {});

    const juce::String& getPluginName() const noexcept { return pluginName; }
    bool hasPlugin() const noexcept { return pluginName.isNotEmpty(); }
    bool isBypassed() const noexcept { return bypassed; }

    PluginSlotBusyState getBusyState() const noexcept { return busyState; }
    bool isLoading() const noexcept { return busyState == PluginSlotBusyState::loading; }
    bool isRemoving() const noexcept { return busyState == PluginSlotBusyState::removing; }
    bool isBusy() const noexcept { return busyState != PluginSlotBusyState::none; }

    /** 设置旁通状态，并通知 listener。 */
    void setBypassed (bool shouldBypass);

    /** 设置当前槽位是否作为拖拽放置目标高亮显示。 */
    void setDropTargetHighlighted (bool shouldHighlight);

    /** 设置侧链可用性与当前来源显示（空字符串表示未选择）。 */
    void setSidechainState (bool supported, const juce::String& sourceLabel);

    /** 锁定设置后仅允许旁通切换，禁止拖拽与其它右键菜单操作。 */
    void setSettingsLocked (bool locked);

    /** 设置所属轨道索引（跨轨道拖拽时用于标识来源）。 */
    void setOwnerTrackIndex (int newTrackIndex) noexcept { ownerTrackIndex = newTrackIndex; }

    //==============================================================================
    void addListener (Listener* listener) { listeners.add (listener); }
    void removeListener (Listener* listener) { listeners.remove (listener); }

    //==============================================================================
    void paint (juce::Graphics& g) override;
    void mouseDown (const juce::MouseEvent& event) override;
    void mouseDrag (const juce::MouseEvent& event) override;
    void mouseUp (const juce::MouseEvent& event) override;
    void mouseDoubleClick (const juce::MouseEvent& event) override;
    void resized() override;

private:
    //==============================================================================
    void showContextMenu (juce::Point<int> clickPos);
    void toggleBypass();
    bool shouldShowPowerButton() const;
    juce::Rectangle<int> getPowerButtonBounds() const;
    void drawPowerButton (juce::Graphics& g);
    void showRenameEditor();
    void commitRename (bool accept);

    /** 依据 busyState / pluginName / bypassed 统一刷新显示文本。 */
    void updateDisplay();

    //==============================================================================
    int slotIndex;
    int ownerTrackIndex = -1;
    juce::String pluginName;
    bool bypassed = false;

    PluginSlotBusyState busyState = PluginSlotBusyState::none;
    juce::String busyPluginName;
    juce::String displayText;

    /** 插件是否声明了侧链输入总线，以及当前选中的来源轨道名。 */
    bool sidechainSupported = false;
    juce::String sidechainSourceLabel;

    bool dropTargetHighlighted = false;
    bool settingsLocked = false;
    bool isDragging = false;
    bool powerButtonPressed = false;
    juce::TextEditor renameEditor;
    juce::Point<int> mouseDownPos;
    static constexpr int dragThresholdPixels = 6;

    juce::ListenerList<Listener> listeners;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginSlotComponent)
};

} // namespace minimixer
