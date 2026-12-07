#pragma once

#include <JuceHeader.h>
#include <memory>
#include <vector>
#include "LevelMeterComponent.h"
#include "FaderComponent.h"
#include "PluginSlotComponent.h"
#include "SendRackComponent.h"
#include "CompactScrollBar.h"

namespace minimixer
{

//==============================================================================
static constexpr int maxNumPluginSlots = 32;

//==============================================================================
/** 通道条静音按钮：自绘耳机图标。

    未静音时使用高亮强调色，静音时转为暗色，按钮保持正方形。
*/
class MuteButtonComponent  : public juce::Button
{
public:
    MuteButtonComponent();

    void paintButton (juce::Graphics& g, bool shouldDrawButtonAsHighlighted,
                      bool shouldDrawButtonAsDown) override;

    /** 设置描边颜色（与轨道名文字颜色保持同步）。 */
    void setOutlineColour (juce::Colour colour);

private:
    juce::Colour outlineColour { juce::Colours::transparentBlack };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MuteButtonComponent)
};

//==============================================================================
/** 单通道条组件。

    插件机架只显示已加载或加载中的槽位，末尾提供添加入口；
    插件区与发送区下方为占满整条宽度的输出推子，数值显示在推子上方；
    最底部依次为轨道名与静音按钮
*/
class ChannelStripComponent  : public juce::Component,
                               public juce::DragAndDropTarget,
                               public PluginSlotComponent::Listener,
                               public FaderComponent::Listener
{
public:
    //==============================================================================
    class Listener
    {
    public:
        virtual ~Listener() = default;

        virtual void channelStripParameterChanged (int trackIndex,
                                                   const juce::String& parameterName,
                                                   const juce::String& valueText) = 0;
        virtual void trackRoutingChanged (int trackIndex, int inputId, int outputId) = 0;
        virtual void trackNameChanged (int trackIndex, const juce::String& newName) = 0;
        virtual void trackColourChanged (int trackIndex, juce::Colour colour) = 0;
        virtual void trackMuteChanged (int trackIndex, bool muted) = 0;
        virtual void pluginRackHeightRatioChanged (int trackIndex, float ratio) = 0;
        virtual void sendRackHeightRatioChanged (int trackIndex, float ratio, bool onlyThisTrack) = 0;
        virtual void pluginSlotSidechainRequested (int trackIndex, int slotIndex) = 0;
        virtual void pluginSlotClicked (int trackIndex, int slotIndex) = 0;
        virtual void pluginSlotReplaceRequested (int trackIndex, int slotIndex) = 0;
        virtual void pluginSlotBypassToggled (int trackIndex, int slotIndex, bool shouldBypass) = 0;
        virtual void pluginSlotDeleteRequested (int trackIndex, int slotIndex) = 0;
        virtual void pluginSlotCopyRequested (int trackIndex, int slotIndex) = 0;
        virtual void pluginSlotPasteRequested (int trackIndex, int slotIndex) = 0;
        virtual void pluginSlotMoveRequested (int fromTrackIndex, int fromSlotIndex,
                                              int toTrackIndex, int toSlotIndex) = 0;
        virtual void pluginSlotDuplicateRequested (int fromTrackIndex, int fromSlotIndex,
                                                   int toTrackIndex, int toSlotIndex) = 0;
        virtual void pluginSlotLoadCancelRequested (int trackIndex, int slotIndex) = 0;
        virtual void pluginSlotRenameRequested (int trackIndex, int slotIndex,
                                                const juce::String& newName) = 0;
    };

    //==============================================================================
    explicit ChannelStripComponent (const juce::String& channelName = {});
    ~ChannelStripComponent() override = default;

    //==============================================================================
    void addListener (Listener* listener) { listeners.add (listener); }
    void removeListener (Listener* listener) { listeners.remove (listener); }

    //==============================================================================
    /** 设置该通道条所属轨道索引。 */
    void setTrackIndex (int newTrackIndex) noexcept
    {
        trackIndex = newTrackIndex;

        for (auto& slot : pluginSlots)
            slot->setOwnerTrackIndex (newTrackIndex);

        sendRack.setTrackIndex (newTrackIndex);
    }
    int getTrackIndex() const noexcept              { return trackIndex; }

    /** 通道条顶部显示的名称（双击可直接编辑）。 */
    void setChannelName (const juce::String& name);

    /** 设置静音状态（不触发 listener，用于恢复状态）。 */
    void setMuted (bool shouldMute);
    bool isMuted() const noexcept              { return muteButton.getToggleState(); }

    /** 切换轨道类型：BUS 轨隐藏输入通道选择，改为显示类型标识。 */
    void setTrackKind (bool shouldBeBus);

    /** 设置多选高亮状态。 */
    void setTrackSelected (bool selected);

    /** 设置轨道名称背景及轨道底色轻度着色；透明色恢复默认外观。 */
    void setTrackColour (juce::Colour colour);
    juce::Colour getTrackColour() const noexcept { return trackColour; }
    void showTrackColourSelector();

    /** 刷新某个插件槽的侧链支持状态与当前来源显示。 */
    void setPluginSidechainState (int slotIndex, bool supported, const juce::String& sourceLabel);

    /** 锁定设置：禁用路由/改名，插件槽仅保留旁通。 */
    void setSettingsLocked (bool locked);

    /** 刷新通道条顶部的输入/输出路由选项。 */
    void setRoutingOptions (const juce::StringArray& inputLabels,
                            const juce::Array<int>& inputIds,
                            int selectedInputId,
                            const juce::StringArray& outputLabels,
                            const juce::Array<int>& outputIds,
                            int selectedOutputId);

    /** 隐藏/显示顶部的输入/输出选择（普通轨道）。 */
    void setRoutingHidden (bool shouldHide);

    //==============================================================================
    FaderComponent& getOutputFader() noexcept          { return outputFader; }
    void setFaderMaximumDb (double maximumDb);
    SendRackComponent& getSendRack() noexcept           { return sendRack; }
    juce::ComboBox& getInputRoutingCombo() noexcept     { return inputRoutingCombo; }
    juce::ComboBox& getOutputRoutingCombo() noexcept    { return outputRoutingCombo; }

    //==============================================================================
    int getVisiblePluginSlotCount() const noexcept
    {
        return static_cast<int> (visiblePluginSlotIndices.size());
    }

    int getNumPluginSlots() const noexcept { return static_cast<int> (pluginSlots.size()); }
    PluginSlotComponent& getPluginSlot (int index);

    /** 返回当前拥有键盘焦点的插件槽索引；无焦点时返回 -1。 */
    int getFocusedPluginSlotIndex() const;

    /** 一键设置所有已加载插件的旁通状态。 */
    void setAllPluginsBypassed (bool shouldBypass);

    //==============================================================================
    void setPluginSlotInfo (int slotIndex, const juce::String& pluginName, bool isBypassed);

    /** 设置槽位的进行中状态（加载中/卸载中显示提示并屏蔽交互）。 */
    void setPluginSlotBusyState (int slotIndex, PluginSlotBusyState busyState, const juce::String& busyPluginName);

    /** 由主界面同步普通轨道的机架高度比例；不会再次触发 listener。 */
    void setPluginRackHeightRatio (float ratio);
    void setSendRackHeightRatio (float ratio);
    float getSendRackHeightRatio() const noexcept;

    //==============================================================================
    void paint (juce::Graphics& g) override;
    void resized() override;

    //==============================================================================
    // PluginSlotComponent::Listener
    void pluginSlotClicked (int slotIndex) override;
    void pluginSlotReplaceRequested (int slotIndex) override;
    void pluginSlotBypassToggled (int slotIndex, bool shouldBypass) override;
    void pluginSlotDeleteRequested (int slotIndex) override;
    void pluginSlotCopyRequested (int slotIndex) override;
    void pluginSlotPasteRequested (int slotIndex) override;
    void pluginSlotMoveRequested (int fromSlotIndex, int toSlotIndex) override;
    void pluginSlotLoadCancelRequested (int slotIndex) override;
    void pluginSlotRenameRequested (int slotIndex, const juce::String& newName) override;
    void pluginSlotSidechainRequested (int slotIndex) override;

    // FaderComponent::Listener
    void faderValueChanged (FaderComponent* fader) override;

    // juce::DragAndDropTarget
    bool isInterestedInDragSource (const SourceDetails& dragSourceDetails) override;
    void itemDragEnter (const SourceDetails& dragSourceDetails) override;
    void itemDragMove (const SourceDetails& dragSourceDetails) override;
    void itemDragExit (const SourceDetails& dragSourceDetails) override;
    void itemDropped (const SourceDetails& dragSourceDetails) override;

    // juce::Component
    bool keyPressed (const juce::KeyPress& key) override;

private:
    //==============================================================================
    class TrackAppearanceEffect final : public juce::ImageEffectFilter
    {
    public:
        void applyEffect (juce::Image& sourceImage, juce::Graphics& destContext,
                          float scaleFactor, float alpha) override;

        bool boostBrightness = false;
    };

    /** 插件机架与下方控制区之间的可拖动分隔条。 */
    class PluginRackDivider : public juce::Component,
                              public juce::SettableTooltipClient
    {
    public:
        PluginRackDivider();

        std::function<void()> onDragStart;
        std::function<void (int deltaY)> onDrag;
        bool protrudesDownwards = false;

        void paint (juce::Graphics& g) override;
        void mouseDown (const juce::MouseEvent& event) override;
        void mouseDrag (const juce::MouseEvent& event) override;
    };

    class AddPluginButton final : public juce::TextButton
    {
    public:
        explicit AddPluginButton (const juce::String& label)
            : juce::TextButton (label) {}

        std::function<void()> onPopupMenu;

        void mouseDown (const juce::MouseEvent& event) override;
        void mouseDrag (const juce::MouseEvent& event) override;
        void mouseUp (const juce::MouseEvent& event) override;

    private:
        bool popupMenuActive = false;
    };

    /** 通知参数变化。 */
    void notifyParameterChanged (const juce::String& parameterName, const juce::String& valueText);
    void notifyRoutingChanged (bool inputChanged);
    int getSlotIndexAtPoint (juce::Point<int> pos) const;
    void updateDragHoverSlot (int hoverIndex);
    void moveFocusedSlot (int delta);
    void updatePluginSlotVisibility();
    void layoutPluginRack (juce::Rectangle<int>& bounds, int minControlsHeight);
    int getFirstAvailablePluginSlot() const noexcept;
    void showAddPluginMenu();

    //==============================================================================
    juce::Label channelNameLabel;
    juce::String channelName;
    MuteButtonComponent muteButton;
    juce::ComboBox inputRoutingCombo;
    juce::ComboBox outputRoutingCombo;
    juce::Label busLabel;
    bool isBusTrack = false;
    bool routingHidden = false;
    bool trackSelected = false;
    juce::Colour trackColour { juce::uint32 (0) };
    TrackAppearanceEffect trackAppearanceEffect;

    void updateRoutingVisibility();

    juce::Viewport pluginRackViewport;
    CompactScrollBar pluginRackScrollBar { pluginRackViewport.getVerticalScrollBar() };
    juce::Component pluginRackContent;
    AddPluginButton addPluginButton { TRANS ("＋") };
    PluginRackDivider sendRackDivider;
    SendRackComponent sendRack;
    PluginRackDivider pluginRackDivider;
    std::vector<std::unique_ptr<PluginSlotComponent>> pluginSlots;
    std::vector<int> visiblePluginSlotIndices;

    // 小于 0 表示按插件数量自动调整；拖动后保存插件区占可用高度的比例。
    float pluginRackHeightRatio = -1.0f;
    float sendRackHeightRatio = 0.25f;
    int pluginRackDragStartHeight = 0;
    int sendRackDragStartHeight = 0;
    int pluginRackAvailableHeight = 0;
    int pluginAndSendRackHeight = 0;
    int minPluginRackHeight = 0;
    int maxPluginRackHeight = 0;

    FaderComponent outputFader { TRANS("输出"), -60.0, 12.0, 0.0 };

    juce::ListenerList<Listener> listeners;

    /** 所属轨道索引；-1 表示尚未绑定轨道。 */
    int trackIndex = -1;

    bool settingsLocked = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ChannelStripComponent)
};

} // namespace minimixer
