#include "TracksSettingsComponent.h"
#include "../LookAndFeel/MixerLookAndFeel.h"

namespace minimixer
{

namespace
{
    constexpr int rowHeight = 30;
    constexpr int rowGap = 6;
    constexpr int pageWidth = 720;
    constexpr int pageHeight = 560;   // 固定页高，列表超高时内部滚动
}

//==============================================================================
TracksSettingsComponent::TracksSettingsComponent (TrackAdministration& administration)
    : admin (administration)
{
    setSize (pageWidth, pageHeight);

    titleLabel.setText (TRANS ("轨道管理"), juce::dontSendNotification);
    titleLabel.setFont (juce::Font (juce::FontOptions (16.0f)).boldened());
    titleLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getTextColour());
    addAndMakeVisible (titleLabel);

    headerLabel.setText (TRANS ("双击名称可修改；可直接选择轨道输入输出。"),
                         juce::dontSendNotification);
    headerLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getMutedTextColour());
    headerLabel.setFont (juce::Font (juce::FontOptions (13.0f)));
    addAndMakeVisible (headerLabel);

    // 自由添加轨道：音频轨 / BUS 轨
    for (auto* button : { &addAudioButton, &addBusButton })
    {
        button->setColour (juce::TextButton::buttonColourId, MixerLookAndFeel::getSurfaceColour());
        button->setColour (juce::TextButton::textColourOffId, MixerLookAndFeel::getTextColour());
        addAndMakeVisible (*button);
    }

    addAudioButton.onClick = [this]
    {
        admin.addTrackAdmin (TrackKind::audio);
        refresh();
    };

    addBusButton.onClick = [this]
    {
        admin.addTrackAdmin (TrackKind::bus);
        refresh();
    };

    // 列表放入视口：标题与添加按钮固定，轨道行内部滚动
    rowsViewport.setViewedComponent (&rowsContent, false);
    rowsViewport.setScrollBarsShown (true, false);
    addAndMakeVisible (rowsViewport);

    rows.reserve (maxNumTracks);

    for (int i = 0; i < maxNumTracks; ++i)
    {
        auto row = std::make_unique<Row>();

        row->nameLabel.setEditable (false, true, false);
        row->nameLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getTextColour());
        row->nameLabel.setColour (juce::Label::backgroundWhenEditingColourId,
                                  MixerLookAndFeel::getSurfaceColour());
        row->nameLabel.setColour (juce::Label::textWhenEditingColourId,
                                  MixerLookAndFeel::getTextColour());
        row->nameLabel.setFont (juce::Font (juce::FontOptions (14.0f)));
        rowsContent.addAndMakeVisible (row->nameLabel);

        row->kindComboBox.addItem (TRANS ("音频"), 1);
        row->kindComboBox.addItem (TRANS ("BUS"), 2);
        rowsContent.addAndMakeVisible (row->kindComboBox);

        row->inputComboBox.setTooltip (TRANS ("轨道输入"));
        row->outputComboBox.setTooltip (TRANS ("轨道输出"));
        rowsContent.addAndMakeVisible (row->inputComboBox);
        rowsContent.addAndMakeVisible (row->outputComboBox);

        row->visibleToggle.setColour (juce::ToggleButton::textColourId,
                                      MixerLookAndFeel::getTextColour());
        rowsContent.addAndMakeVisible (row->visibleToggle);

        row->removeButton.setColour (juce::TextButton::buttonColourId,
                                     MixerLookAndFeel::getSurfaceColour());
        row->removeButton.setColour (juce::TextButton::textColourOffId,
                                     MixerLookAndFeel::getTextColour());
        rowsContent.addAndMakeVisible (row->removeButton);

        // 闭包捕获行号，实际操作时再取该行绑定的轨道索引
        const int rowIndex = i;

        row->nameLabel.onTextChange = [this, rowIndex]
        {
            if (updatingUI)
                return;

            auto& r = *rows[static_cast<size_t> (rowIndex)];

            if (r.trackIndex < 0)
                return;

            const auto trimmed = r.nameLabel.getText().trim();

            if (trimmed.isEmpty())
            {
                // 文本编辑器仍在运行时不要立即重建文本，延迟到下一轮消息循环
                juce::Component::SafePointer<TracksSettingsComponent> safeThis (this);
                juce::MessageManager::callAsync ([safeThis] { if (safeThis != nullptr) safeThis->refresh(); });
                return;
            }

            admin.setTrackAdminName (r.trackIndex, trimmed);

            juce::Component::SafePointer<TracksSettingsComponent> safeThis (this);
            juce::MessageManager::callAsync ([safeThis] { if (safeThis != nullptr) safeThis->refresh(); });
        };

        row->kindComboBox.onChange = [this, rowIndex]
        {
            if (updatingUI)
                return;

            auto& r = *rows[static_cast<size_t> (rowIndex)];

            if (r.trackIndex < 0)
                return;

            const int id = r.kindComboBox.getSelectedId();
            const auto kind = (id == 2) ? TrackKind::bus : TrackKind::audio;

            admin.setTrackAdminKind (r.trackIndex, kind);
            refresh();
        };

        row->inputComboBox.onChange = [this, rowIndex]
        {
            if (updatingUI)
                return;

            auto& r = *rows[static_cast<size_t> (rowIndex)];

            if (r.trackIndex < 0 || r.inputComboBox.getSelectedId() <= 0)
                return;

            admin.setTrackAdminRouting (r.trackIndex, r.inputComboBox.getSelectedId(), 0);
            refresh();
        };

        row->outputComboBox.onChange = [this, rowIndex]
        {
            if (updatingUI)
                return;

            auto& r = *rows[static_cast<size_t> (rowIndex)];

            if (r.trackIndex < 0 || r.outputComboBox.getSelectedId() <= 0)
                return;

            admin.setTrackAdminRouting (r.trackIndex, 0, r.outputComboBox.getSelectedId());
            refresh();
        };

        row->visibleToggle.onClick = [this, rowIndex]
        {
            if (updatingUI)
                return;

            auto& r = *rows[static_cast<size_t> (rowIndex)];

            if (r.trackIndex < 0)
                return;

            admin.setTrackAdminHidden (r.trackIndex, ! r.visibleToggle.getToggleState());
            refresh();
        };

        row->removeButton.onClick = [this, rowIndex]
        {
            if (updatingUI)
                return;

            auto& r = *rows[static_cast<size_t> (rowIndex)];

            if (r.trackIndex < 0)
                return;

            admin.removeTrackAdmin (r.trackIndex);
            refresh();
        };

        rows.push_back (std::move (row));
    }

    refresh();

    // 构造时 setSize 早于行控件创建，需要再布局一次，否则行控件没有 bounds。
    resized();
}

//==============================================================================
void TracksSettingsComponent::refresh()
{
    updatingUI = true;

    const auto infos = admin.getTrackAdminInfos();

    for (int i = 0; i < static_cast<int> (rows.size()); ++i)
    {
        auto& row = *rows[static_cast<size_t> (i)];
        const bool hasTrack = (i < infos.size());

        row.nameLabel.setVisible (hasTrack);
        row.kindComboBox.setVisible (hasTrack);
        row.inputComboBox.setVisible (hasTrack);
        row.outputComboBox.setVisible (hasTrack);
        row.visibleToggle.setVisible (hasTrack);
        row.removeButton.setVisible (hasTrack);

        if (! hasTrack)
        {
            row.trackIndex = -1;
            continue;
        }

        const auto& info = infos[i];
        row.trackIndex = info.index;

        row.nameLabel.setText (info.name, juce::dontSendNotification);

        const int kindId = (info.kind == TrackKind::bus) ? 2 : 1;
        row.kindComboBox.setSelectedId (kindId, juce::dontSendNotification);
        row.inputComboBox.setVisible (info.kind == TrackKind::audio);

        auto updateRoutingCombo = [] (juce::ComboBox& combo, const juce::StringArray& labels,
                                      const juce::Array<int>& ids, int selectedId)
        {
            combo.clear (juce::dontSendNotification);

            for (int item = 0; item < juce::jmin (labels.size(), ids.size()); ++item)
                combo.addItem (labels[item], ids[item]);

            combo.setSelectedId (selectedId, juce::dontSendNotification);
        };

        updateRoutingCombo (row.inputComboBox, info.inputLabels, info.inputIds, info.selectedInputId);
        updateRoutingCombo (row.outputComboBox, info.outputLabels, info.outputIds, info.selectedOutputId);

        row.visibleToggle.setToggleState (! info.hidden, juce::dontSendNotification);
        row.removeButton.setEnabled (true);   // 允许自由删除，包括最后一条轨道
    }

    // 达到轨道上限后禁用添加按钮
    const bool canAdd = infos.size() < maxNumTracks;
    addAudioButton.setEnabled (canAdd);
    addBusButton.setEnabled (canAdd);

    updatingUI = false;

    // 列表内容高度按实际轨道数计算，页高固定，超出部分由视口滚动
    int visibleRows = 0;

    for (const auto& row : rows)
        if (row->nameLabel.isVisible())
            ++visibleRows;

    rowsContent.setSize (pageWidth - 24, visibleRows * (rowHeight + rowGap));
    resized();
}

//==============================================================================
void TracksSettingsComponent::visibilityChanged()
{
    if (isVisible())
        refresh();
}

//==============================================================================
void TracksSettingsComponent::resized()
{
    auto bounds = getLocalBounds().reduced (12, 12);

    titleLabel.setBounds (bounds.removeFromTop (24));
    bounds.removeFromTop (4);
    headerLabel.setBounds (bounds.removeFromTop (22));
    bounds.removeFromTop (8);

    // 添加轨道按钮行（始终显示在列表上方）
    {
        auto addRow = bounds.removeFromTop (rowHeight);
        addAudioButton.setBounds (addRow.removeFromLeft (110));
        addRow.removeFromLeft (8);
        addBusButton.setBounds (addRow.removeFromLeft (110));
        bounds.removeFromTop (rowGap);
    }

    // 列表视口占满剩余空间；行在 rowsContent 内按固定行距布局，不受可视高度影响
    rowsViewport.setBounds (bounds);

    auto rowArea = rowsContent.getLocalBounds();

    for (auto& row : rows)
    {
        if (! row->nameLabel.isVisible())
            continue;

        auto area = rowArea.removeFromTop (rowHeight);
        layoutRow (*row, area);
        rowArea.removeFromTop (rowGap);
    }
}
//==============================================================================
void TracksSettingsComponent::layoutRow (Row& row, juce::Rectangle<int> area)
{
    // 左侧显示开关、右侧类型与删除按钮固定宽度，中间名称列自适应；
    // 这样即使覆盖层被主窗口宽度压缩，也不会把右侧控件挤出面板。
    row.visibleToggle.setBounds (area.removeFromLeft (24));
    area.removeFromLeft (8);

    row.removeButton.setBounds (area.removeFromRight (48));
    area.removeFromRight (8);

    row.kindComboBox.setBounds (area.removeFromRight (76));
    area.removeFromRight (8);

    row.outputComboBox.setBounds (area.removeFromRight (150));
    area.removeFromRight (8);

    if (row.inputComboBox.isVisible())
    {
        row.inputComboBox.setBounds (area.removeFromRight (150));
        area.removeFromRight (8);
    }

    row.nameLabel.setBounds (area);
}

} // namespace minimixer
