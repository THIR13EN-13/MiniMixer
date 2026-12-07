#pragma once

#include <JuceHeader.h>

namespace minimixer
{

//==============================================================================
/** 轨道类型。

    - audio：普通音频轨，有硬件输入。
    - bus：BUS 轨，无硬件输入，可接收任意其它轨道的发送。
*/
enum class TrackKind
{
    audio = 0,
    bus = 1
};

//==============================================================================
/** 供「轨道管理」页展示的单条轨道摘要。 */
struct TrackAdminInfo
{
    int index = 0;
    juce::String name;
    TrackKind kind = TrackKind::audio;
    bool hidden = false;
    juce::StringArray inputLabels;
    juce::Array<int> inputIds;
    int selectedInputId = 0;
    juce::StringArray outputLabels;
    juce::Array<int> outputIds;
    int selectedOutputId = 0;
};

//==============================================================================
/** 轨道管理页与主界面之间的操作接口。 */
class TrackAdministration
{
public:
    virtual ~TrackAdministration() = default;

    virtual juce::Array<TrackAdminInfo> getTrackAdminInfos() const = 0;
    virtual void setTrackAdminName (int index, const juce::String& newName) = 0;
    virtual void setTrackAdminHidden (int index, bool hidden) = 0;
    virtual void setTrackAdminKind (int index, TrackKind kind) = 0;
    virtual void setTrackAdminRouting (int index, int inputId, int outputId) = 0;
    virtual void removeTrackAdmin (int index) = 0;
    virtual void addTrackAdmin (TrackKind kind) = 0;
};

} // namespace minimixer
