#pragma once

#include <JuceHeader.h>
#include <map>
#include "../Components/ChannelStripComponent.h"
#include "ShortcutInputSource.h"

namespace minimixer
{

//==============================================================================
/** 可在设置中配置的全局动作。 */
enum class GlobalShortcutAction
{
    bringWindowToFront,

    numActions
};

//==============================================================================
/** 插件槽 bypass 快捷键的触发模式。 */
enum class SlotShortcutMode
{
    cycleToggle,    /**< 点按循环：每次按下在旁通/不旁通之间切换。 */
    holdToggle      /**< 长按切换：按住时临时进入相反状态，释放后恢复默认旁通状态。 */
};

//==============================================================================
/** 单个插件槽的快捷键配置。 */
struct SlotShortcut
{
    ShortcutInputSource inputSource;    /**< 快捷键输入源；isValid() 为 false 表示未设置。 */
    bool defaultBypassed = false;       /**< 默认是否旁通（preset 加载完成/关闭全局旁通时应用；长按模式释放后恢复至此状态）。 */
    SlotShortcutMode mode = SlotShortcutMode::cycleToggle;

    bool isAssigned() const noexcept { return inputSource.isValid(); }
    void clear() { inputSource = {}; defaultBypassed = false; mode = SlotShortcutMode::cycleToggle; }

    /** 如果输入源是键盘按键，则返回该按键；否则返回无效 KeyPress。 */
    juce::KeyPress getKeyPress() const noexcept { return inputSource.isKeyboard() ? inputSource.keyPress : juce::KeyPress(); }

    std::unique_ptr<juce::XmlElement> toXml (const juce::String& tagName) const;
    bool fromXml (const juce::XmlElement& xml);
};

//==============================================================================
/** 匹配到的「轨道 + 槽位」组合。 */
struct TrackSlotMatch
{
    int trackIndex = 0;
    int slotIndex  = 0;
};

//==============================================================================
/** 应用级快捷键配置，负责持久化与查询。 */
class ShortcutSettings
{
public:
    //==============================================================================
    ShortcutSettings();

    //==============================================================================
    /** 重置为默认快捷键（保留当前未设置项为空）。 */
    void resetToDefaults();

    //==============================================================================
    /** 全局动作对应的快捷键。 */
    juce::KeyPress getGlobalShortcut (GlobalShortcutAction action) const;
    void setGlobalShortcut (GlobalShortcutAction action, const juce::KeyPress& key);

    //==============================================================================
    /** 指定轨道上某个插槽的 bypass 快捷键配置（未配置时返回空配置）。 */
    const SlotShortcut& getSlotShortcut (int trackIndex, int slotIndex) const;
    void setSlotShortcut (int trackIndex, int slotIndex, const SlotShortcut& shortcut);

    /** 查找所有绑定到指定输入源的「轨道 + 槽位」（允许多个槽位共享同一来源）。 */
    juce::Array<TrackSlotMatch> findSlotMatchesForInputSource (const ShortcutInputSource& source) const;

    /** 兼容旧代码：查找所有绑定到指定按键的「轨道 + 槽位」。 */
    juce::Array<TrackSlotMatch> findSlotMatchesForKey (const juce::KeyPress& key) const;

    /** 删除轨道时同步移动快捷键配置：删除该轨并让后续轨道的索引前移。 */
    void removeTrack (int trackIndex);

    /** 拖动排序后同步移动快捷配置：把 fromIndex 的配置移动到 toIndex。 */
    void moveTrack (int fromIndex, int toIndex);

    //==============================================================================
    /** 指定轨道的静音快捷键（未配置时返回空来源）。 */
    const ShortcutInputSource& getTrackMuteShortcut (int trackIndex) const;
    void setTrackMuteShortcut (int trackIndex, const ShortcutInputSource& source);

    /** 查找所有绑定了静音快捷键的轨道。 */
    juce::Array<int> findTrackMuteMatches (const ShortcutInputSource& source) const;

    //==============================================================================
    /** 将整个配置序列化为 XML。 */
    std::unique_ptr<juce::XmlElement> toXml() const;

    /** 从 XML 反序列化；失败时保持当前值。 */
    bool fromXml (const juce::XmlElement& xml);

    /** 返回适合写入 PropertiesFile 的 XML 字符串。 */
    juce::String toXmlString() const;

    /** 从 PropertiesFile 字符串加载。 */
    bool fromXmlString (const juce::String& text);

    //==============================================================================
    static juce::String getGlobalShortcutActionName (GlobalShortcutAction action);
    static juce::String getGlobalShortcutActionDescription (GlobalShortcutAction action);
    static juce::String slotShortcutModeToString (SlotShortcutMode mode);
    static SlotShortcutMode stringToSlotShortcutMode (const juce::String& text);

private:
    //==============================================================================
    std::array<juce::KeyPress, static_cast<size_t> (GlobalShortcutAction::numActions)> globalShortcuts;

    /** 每个轨道各自一套槽位快捷键（键为轨道索引）。 */
    std::map<int, std::array<SlotShortcut, maxNumPluginSlots>> trackSlotShortcuts;

    /** 每条轨道的静音快捷键（键为轨道索引）。 */
    std::map<int, ShortcutInputSource> trackMuteShortcuts;

    JUCE_LEAK_DETECTOR (ShortcutSettings)
};

} // namespace minimixer
