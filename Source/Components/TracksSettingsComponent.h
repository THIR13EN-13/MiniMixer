#pragma once

#include <JuceHeader.h>
#include <memory>
#include <vector>
#include "TrackAdministration.h"
#include "../Mixer/MixerTrack.h"

namespace minimixer
{

//==============================================================================
/** 设置窗口中的「轨道」选项卡：集中管理所有轨道。

    支持：重命名、切换类型（音频 / BUS）、显示/隐藏、删除。
*/
class TracksSettingsComponent  : public juce::Component
{
public:
    explicit TracksSettingsComponent (TrackAdministration& administration);
    ~TracksSettingsComponent() override = default;

    //==============================================================================
    void resized() override;
    void visibilityChanged() override;

private:
    //==============================================================================
    struct Row
    {
        juce::Label nameLabel;
        juce::ComboBox kindComboBox;
        juce::ComboBox inputComboBox;
        juce::ComboBox outputComboBox;
        juce::ToggleButton visibleToggle;
        juce::TextButton removeButton { TRANS ("删除") };
        int trackIndex = -1;
    };

    void refresh();
    void layoutRow (Row& row, juce::Rectangle<int> area);

    //==============================================================================
    TrackAdministration& admin;

    juce::Label titleLabel;
    juce::Label headerLabel;
    juce::TextButton addAudioButton { TRANS ("＋ 音频轨") };
    juce::TextButton addBusButton { TRANS ("＋ BUS 轨") };

    // 轨道列表独立滚动，窗口高度不足时不再压缩行高
    juce::Viewport rowsViewport;
    juce::Component rowsContent;

    std::vector<std::unique_ptr<Row>> rows;

    bool updatingUI = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TracksSettingsComponent)
};

} // namespace minimixer
