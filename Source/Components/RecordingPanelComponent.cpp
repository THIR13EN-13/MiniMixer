#include "RecordingPanelComponent.h"

#include <algorithm>

namespace minimixer
{

//==============================================================================
RecordingWindow::RecordingWindow()
    : juce::DocumentWindow (TRANS ("多轨录音"),
                            MixerLookAndFeel::getSurfaceColour(),
                            juce::DocumentWindow::closeButton)
{
    setUsingNativeTitleBar (true);
    setResizable (true, false);
    setResizeLimits (760, 440, 1900, 1200);
}

//==============================================================================
TransportIconButton::TransportIconButton (Icon iconType, const juce::String& tooltipText)
    : juce::Button ("transport"), icon (iconType)
{
    setTooltip (tooltipText);
}

void TransportIconButton::setIcon (Icon newIcon)
{
    if (icon == newIcon)
        return;

    icon = newIcon;
    repaint();
}

void TransportIconButton::paintButton (juce::Graphics& g, bool shouldDrawHighlighted, bool shouldDrawDown)
{
    auto bounds = getLocalBounds().toFloat().reduced (2.0f);

    auto background = MixerLookAndFeel::getElevatedColour();

    if (shouldDrawDown)
        background = background.brighter (0.14f);
    else if (shouldDrawHighlighted)
        background = background.brighter (0.07f);

    g.setColour (background);
    g.fillRoundedRectangle (bounds, 5.0f);

    g.setColour (MixerLookAndFeel::getBorderColour());
    g.drawRoundedRectangle (bounds, 5.0f, 1.0f);

    auto iconArea = bounds.reduced (11.0f);

    auto iconColour = icon == Icon::record ? juce::Colour (0xFFE2493F)
                                           : MixerLookAndFeel::getTextColour();

    if (! isEnabled())
        iconColour = iconColour.withAlpha (0.35f);

    g.setColour (iconColour);

    switch (icon)
    {
        case Icon::record:
            g.fillEllipse (iconArea);
            break;

        case Icon::stop:
            g.fillRoundedRectangle (iconArea.reduced (1.0f), 2.0f);
            break;

        case Icon::play:
        {
            juce::Path triangle;
            triangle.addTriangle (iconArea.getX() + 2.0f, iconArea.getY(),
                                  iconArea.getX() + 2.0f, iconArea.getBottom(),
                                  iconArea.getRight(), iconArea.getCentreY());
            g.fillPath (triangle);
            break;
        }
    }
}

//==============================================================================
HorizontalLevelMeter::HorizontalLevelMeter()
{
    setInterceptsMouseClicks (false, false);
    startTimerHz (30);
}

void HorizontalLevelMeter::setLevelsDb (float leftDb, float rightDb)
{
    targetLeftDb.set (juce::jlimit (minDb, maxDb, leftDb));
    targetRightDb.set (juce::jlimit (minDb, maxDb, rightDb));
}

void HorizontalLevelMeter::updateChannel (ChannelState& state, float targetDb)
{
    // 上升立即跟随，下降平滑回落
    if (targetDb >= state.displayedDb)
        state.displayedDb = targetDb;
    else
        state.displayedDb = juce::jmax (targetDb, state.displayedDb - 2.5f);

    if (state.displayedDb >= state.peakDb)
    {
        state.peakDb = state.displayedDb;
        state.peakHoldSeconds = 1.5f;
    }
    else if (state.peakHoldSeconds > 0.0f)
    {
        state.peakHoldSeconds -= 0.033f;
    }
    else
    {
        state.peakDb = juce::jmax (state.displayedDb, state.peakDb - 1.5f);
    }
}

void HorizontalLevelMeter::timerCallback()
{
    updateChannel (leftChannel, targetLeftDb.get());
    updateChannel (rightChannel, targetRightDb.get());
    repaint();
}

void HorizontalLevelMeter::paintChannel (juce::Graphics& g,
                                         juce::Rectangle<float> area,
                                         const ChannelState& state)
{
    g.setColour (MixerLookAndFeel::getSurfaceColour().brighter (0.10f));
    g.fillRect (area);

    const auto norm = juce::jlimit (0.0f, 1.0f, (state.displayedDb - minDb) / (maxDb - minDb));

    if (norm > 0.002f)
    {
        juce::ColourGradient gradient (MixerLookAndFeel::getMeterGreen(), area.getX(), 0.0f,
                                       MixerLookAndFeel::getMeterRed(), area.getRight(), 0.0f, false);
        gradient.addColour (0.72, MixerLookAndFeel::getMeterYellow());

        g.setGradientFill (gradient);
        g.fillRect (area.withWidth (juce::jmax (2.0f, area.getWidth() * norm)));
    }

    if (state.peakDb > minDb)
    {
        const auto peakX = area.getX()
                             + area.getWidth()
                                   * juce::jlimit (0.0f, 1.0f, (state.peakDb - minDb) / (maxDb - minDb));

        g.setColour (juce::Colours::white.withAlpha (0.9f));
        g.fillRect (juce::Rectangle<float> (juce::jlimit (area.getX(), area.getRight() - 2.0f, peakX - 1.0f),
                                            area.getY(), 2.0f, area.getHeight()));
    }
}

void HorizontalLevelMeter::paint (juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();

    g.setColour (MixerLookAndFeel::getSurfaceColour());
    g.fillRect (bounds);

    g.setColour (MixerLookAndFeel::getBorderColour());
    g.drawRect (bounds, 1.0f);

    auto inner = bounds.reduced (1.0f);

    if (inner.getHeight() <= 2.0f)
        return;

    const auto barHeight = (inner.getHeight() - 1.0f) * 0.5f;
    auto leftBar = inner.removeFromTop (barHeight);
    inner.removeFromTop (1.0f);

    paintChannel (g, leftBar, leftChannel);
    paintChannel (g, inner, rightChannel);
}

//==============================================================================
struct RecordingPanelComponent::Lane
{
    std::unique_ptr<juce::Label> caption;
    std::unique_ptr<juce::ComboBox> combo;
    std::unique_ptr<juce::TextButton> removeButton;
    std::unique_ptr<HorizontalLevelMeter> levelMeter;
    std::unique_ptr<RecordingWaveformComponent> waveform;
    std::shared_ptr<RecordingWaveformData> data;
    int selectedTrack = -1;
};

//==============================================================================
RecordingPanelComponent::RecordingPanelComponent()
{
    folderCaption.setText (TRANS ("保存到"), juce::dontSendNotification);
    folderCaption.setFont (juce::Font (juce::FontOptions (13.0f)));
    folderCaption.setColour (juce::Label::textColourId, MixerLookAndFeel::getMutedTextColour());
    folderCaption.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (folderCaption);

    folderLabel.setFont (juce::Font (juce::FontOptions (12.0f)));
    folderLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getTextColour());
    folderLabel.setJustificationType (juce::Justification::centredLeft);
    folderLabel.setMinimumHorizontalScale (1.0f);
    addAndMakeVisible (folderLabel);

    chooseFolderButton.setTooltip (TRANS ("选择录音文件的保存文件夹"));
    chooseFolderButton.onClick = [this]
    {
        fileChooser = std::make_unique<juce::FileChooser> (
            TRANS ("选择录音保存文件夹"),
            currentFolder.getFullPathName().isNotEmpty() ? currentFolder
                                                         : juce::File::getSpecialLocation (juce::File::userMusicDirectory),
            "*");

        juce::Component::SafePointer<RecordingPanelComponent> safeThis (this);
        fileChooser->launchAsync (juce::FileBrowserComponent::openMode
                                      | juce::FileBrowserComponent::canSelectDirectories,
                                  [safeThis] (const juce::FileChooser& chooser)
                                  {
                                      if (safeThis == nullptr)
                                          return;

                                      const auto result = chooser.getResult();

                                      if (result == juce::File{})
                                          return;

                                      safeThis->setFolder (result);

                                      if (safeThis->onFolderChanged != nullptr)
                                          safeThis->onFolderChanged (result);
                                  });
    };
    addAndMakeVisible (chooseFolderButton);

    statusLabel.setFont (juce::Font (juce::FontOptions (12.0f)));
    statusLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getMutedTextColour());
    statusLabel.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (statusLabel);

    //==========================================================================
    // 底部操作按钮
    recordButton.onClick = [this]
    {
        if (recordingInProgress)
        {
            if (onStopRecording != nullptr)
                onStopRecording();

            return;
        }

        if (onStartRecording != nullptr)
            onStartRecording (getSelectedTracks());
    };
    playButton.onClick = [this]
    {
        if (playbackInProgress)
        {
            if (onStopPlayback != nullptr)
                onStopPlayback();

            return;
        }

        if (onPlay != nullptr)
            onPlay();
    };
    addLaneButton.setTooltip (TRANS ("添加一条录音轨"));
    addLaneButton.onClick = [this] { addLane(); };

    addAndMakeVisible (recordButton);
    addAndMakeVisible (playButton);
    addAndMakeVisible (addLaneButton);

    //==========================================================================
    // 录音轨区域（可滚动）
    laneViewport.setScrollBarsShown (true, false);
    laneViewport.setViewedComponent (&laneHolder, false);
    addAndMakeVisible (laneViewport);

    addLane();

    setState (false, false, false, TRANS ("选择轨道与保存文件夹后开始录音"));
}

RecordingPanelComponent::~RecordingPanelComponent() = default;

//==============================================================================
void RecordingPanelComponent::addLane()
{
    if (recordingInProgress || static_cast<int> (lanes.size()) >= maxLanes)
        return;

    auto lane = std::make_unique<Lane>();
    auto* lanePtr = lane.get();

    lane->caption = std::make_unique<juce::Label>();
    lane->caption->setFont (juce::Font (juce::FontOptions (12.0f)).boldened());
    lane->caption->setColour (juce::Label::textColourId, MixerLookAndFeel::getMutedTextColour());
    lane->caption->setJustificationType (juce::Justification::centredLeft);
    laneHolder.addAndMakeVisible (*lane->caption);

    lane->combo = std::make_unique<juce::ComboBox>();
    lane->combo->setTooltip (TRANS ("录制该轨道的原始输入（不经过插件处理）"));
    lane->combo->onChange = [this, lanePtr]
    {
        const int optionIndex = lanePtr->combo->getSelectedId() - 1;

        lanePtr->selectedTrack = (optionIndex >= 0 && optionIndex < static_cast<int> (trackOptions.size()))
                                     ? trackOptions[static_cast<size_t> (optionIndex)].index
                                     : -1;
    };
    laneHolder.addAndMakeVisible (*lane->combo);

    lane->levelMeter = std::make_unique<HorizontalLevelMeter>();
    laneHolder.addAndMakeVisible (*lane->levelMeter);

    lane->removeButton = std::make_unique<juce::TextButton> (juce::String::fromUTF8 ("\xc3\x97"));
    lane->removeButton->setTooltip (TRANS ("移除该录音轨"));
    lane->removeButton->onClick = [this, lanePtr]
    {
        juce::Component::SafePointer<RecordingPanelComponent> safeThis (this);
        juce::MessageManager::callAsync ([safeThis, lanePtr]
        {
            if (safeThis != nullptr)
                safeThis->removeLane (lanePtr);
        });
    };
    laneHolder.addAndMakeVisible (*lane->removeButton);

    lane->waveform = std::make_unique<RecordingWaveformComponent>();
    lane->waveform->onZoom = [this] (double factor, double atSeconds) { zoomBy (factor, atSeconds); };
    lane->waveform->onPan = [this] (double deltaSeconds) { panBy (deltaSeconds); };
    lane->waveform->onSeek = [this] (double seconds) { seekTo (seconds); };
    lane->waveform->onSelectionChanged = [this] (double startSeconds, double endSeconds)
    {
        loopRangeStart = startSeconds;
        loopRangeEnd = endSeconds;
        applySelectionToLanes();

        if (onLoopRangeChanged != nullptr)
            onLoopRangeChanged (startSeconds, endSeconds);
    };
    lane->waveform->onSelectionCleared = [this] { clearLoopSelection(); };
    laneHolder.addAndMakeVisible (*lane->waveform);

    lanes.push_back (std::move (lane));

    applyTrackOptionsToLane (*lanes.back());

    if (loopRangeEnd > loopRangeStart)
        lanes.back()->waveform->setLoopRange (loopRangeStart, loopRangeEnd);

    updateLaneControls();
    layoutLanes();
}

void RecordingPanelComponent::removeLane (Lane* lane)
{
    if (recordingInProgress || lanes.size() <= 1)
        return;

    const auto it = std::find_if (lanes.begin(), lanes.end(),
                                  [lane] (const std::unique_ptr<Lane>& candidate)
                                  {
                                      return candidate.get() == lane;
                                  });

    if (it == lanes.end())
        return;

    lanes.erase (it);

    updateLaneControls();
    layoutLanes();
    resetView();

    if (onLaneRemoved != nullptr)
        onLaneRemoved();
}

void RecordingPanelComponent::applyTrackOptionsToLane (Lane& lane)
{
    const int previousTrack = lane.selectedTrack;

    lane.combo->clear (juce::dontSendNotification);

    for (size_t i = 0; i < trackOptions.size(); ++i)
        lane.combo->addItem (trackOptions[i].name, static_cast<int> (i) + 1);

    int idToSelect = trackOptions.empty() ? 0 : 1;

    for (size_t i = 0; i < trackOptions.size(); ++i)
        if (trackOptions[i].index == previousTrack)
            idToSelect = static_cast<int> (i) + 1;

    lane.combo->setSelectedId (idToSelect, juce::dontSendNotification);

    lane.selectedTrack = (idToSelect > 0 && idToSelect <= static_cast<int> (trackOptions.size()))
                             ? trackOptions[static_cast<size_t> (idToSelect - 1)].index
                             : -1;
}

void RecordingPanelComponent::updateLaneControls()
{
    for (size_t i = 0; i < lanes.size(); ++i)
    {
        auto& lane = *lanes[i];

        lane.caption->setText (TRANS ("轨道") + " " + juce::String (static_cast<int> (i) + 1),
                               juce::dontSendNotification);

        lane.removeButton->setVisible (lanes.size() > 1);
        lane.waveform->setShowTimeRuler (i == 0);
    }

    addLaneButton.setEnabled (static_cast<int> (lanes.size()) < maxLanes);
}

//==============================================================================
void RecordingPanelComponent::setTracks (const std::vector<TrackOption>& options)
{
    trackOptions = options;

    for (auto& lane : lanes)
        applyTrackOptionsToLane (*lane);
}

int RecordingPanelComponent::getLaneCount() const
{
    return juce::jmax (1, static_cast<int> (lanes.size()));
}

std::vector<int> RecordingPanelComponent::getSelectedTracks() const
{
    std::vector<int> result;
    result.reserve (lanes.size());

    for (const auto& lane : lanes)
        result.push_back (lane->selectedTrack);

    return result;
}

//==============================================================================
void RecordingPanelComponent::setFolder (const juce::File& folder)
{
    currentFolder = folder;
    updateFolderLabel();
}

void RecordingPanelComponent::updateFolderLabel()
{
    if (currentFolder.getFullPathName().isEmpty())
        folderLabel.setText (TRANS ("尚未选择（录音前需先选择）"), juce::dontSendNotification);
    else
        folderLabel.setText (currentFolder.getFullPathName(), juce::dontSendNotification);

    folderLabel.setTooltip (currentFolder.getFullPathName());
}

//==============================================================================
void RecordingPanelComponent::setLaneLevels (int lane, float leftDb, float rightDb)
{
    if (lane < 0 || lane >= static_cast<int> (lanes.size()))
        return;

    lanes[static_cast<size_t> (lane)]->levelMeter->setLevelsDb (leftDb, rightDb);
}

//==============================================================================
void RecordingPanelComponent::setWaveformData (int laneIndex, std::shared_ptr<RecordingWaveformData> data)
{
    if (laneIndex < 0 || laneIndex >= static_cast<int> (lanes.size()))
        return;

    auto& lane = *lanes[static_cast<size_t> (laneIndex)];
    lane.data = std::move (data);

    if (lane.data == nullptr)
        lane.waveform->clearData();
    else
        lane.waveform->setData (lane.data);

    // 新数据对应新的时间轴，旧的框选不再有意义
    clearLoopSelection();

    resetView();
}

void RecordingPanelComponent::applySelectionToLanes()
{
    for (auto& lane : lanes)
        lane->waveform->setLoopRange (loopRangeStart, loopRangeEnd);
}

void RecordingPanelComponent::clearLoopSelection()
{
    if (loopRangeEnd <= loopRangeStart)
        return;

    loopRangeStart = -1.0;
    loopRangeEnd = -1.0;

    for (auto& lane : lanes)
        lane->waveform->clearLoopRange();

    if (onLoopRangeChanged != nullptr)
        onLoopRangeChanged (-1.0, -1.0);
}

void RecordingPanelComponent::notifyWaveformDataUpdated (int laneIndex)
{
    if (laneIndex < 0 || laneIndex >= static_cast<int> (lanes.size()))
        return;

    const double total = getTotalLengthSeconds();

    if (total <= 0.0)
        return;

    if (fullView)
    {
        // 用户没有缩放：始终显示完整录音，波形从左侧逐步增长
        viewStart = 0.0;
        viewLength = total;
    }
    else if (viewStart + viewLength < total - 1.0e-6)
    {
        // 用户已放大：跟随最新录到的位置滚动
        viewStart = juce::jmax (0.0, total - viewLength);
    }

    applyViewToLanes();
    lanes[static_cast<size_t> (laneIndex)]->waveform->repaint();
}

void RecordingPanelComponent::clearWaveforms()
{
    for (auto& lane : lanes)
    {
        lane->data.reset();
        lane->waveform->clearData();
    }

    resetView();
}

void RecordingPanelComponent::setPlaybackPosition (double seconds)
{
    playheadSeconds = juce::jmax (0.0, seconds);

    for (auto& lane : lanes)
        lane->waveform->setPlayhead (playheadSeconds);
}

//==============================================================================
double RecordingPanelComponent::getTotalLengthSeconds() const
{
    double total = 0.0;

    for (const auto& lane : lanes)
        if (lane->data != nullptr)
            total = juce::jmax (total, lane->data->lengthSeconds);

    return total;
}

void RecordingPanelComponent::resetView()
{
    fullView = true;
    viewStart = 0.0;
    viewLength = juce::jmax (0.05, getTotalLengthSeconds());
    applyViewToLanes();
}

void RecordingPanelComponent::applyViewToLanes()
{
    for (auto& lane : lanes)
        lane->waveform->setViewRange (viewStart, viewLength);
}

void RecordingPanelComponent::zoomBy (double factor, double atSeconds)
{
    const double total = getTotalLengthSeconds();

    if (total <= 0.0)
        return;

    const double minLength = juce::jmin (total, 0.05);
    const double newLength = juce::jlimit (minLength, total, viewLength / juce::jmax (0.01, factor));

    fullView = newLength >= total - 1.0e-6;

    const double anchor = viewLength > 0.0
                              ? juce::jlimit (0.0, 1.0, (atSeconds - viewStart) / viewLength)
                              : 0.5;

    viewLength = newLength;
    viewStart = juce::jlimit (0.0, juce::jmax (0.0, total - newLength), atSeconds - anchor * newLength);

    applyViewToLanes();
}

void RecordingPanelComponent::panBy (double deltaSeconds)
{
    fullView = false;
    viewStart = juce::jlimit (0.0, juce::jmax (0.0, getTotalLengthSeconds() - viewLength),
                              viewStart + deltaSeconds);
    applyViewToLanes();
}

void RecordingPanelComponent::seekTo (double seconds)
{
    const double total = getTotalLengthSeconds();
    const double clamped = juce::jlimit (0.0, juce::jmax (0.0, total), seconds);

    setPlaybackPosition (clamped);

    if (onSeek != nullptr)
        onSeek (clamped);
}

//==============================================================================
void RecordingPanelComponent::setState (bool isRecording, bool isPlaying, bool hasRecording,
                                        const juce::String& statusText)
{
    recordingInProgress = isRecording;
    playbackInProgress = isPlaying;

    recordButton.setEnabled (true);
    recordButton.setIcon (isRecording ? TransportIconButton::Icon::stop
                                      : TransportIconButton::Icon::record);
    recordButton.setTooltip (isRecording ? TRANS ("停止录音") : TRANS ("开始录音"));

    playButton.setEnabled (hasRecording || isPlaying);
    playButton.setIcon (isPlaying ? TransportIconButton::Icon::stop
                                  : TransportIconButton::Icon::play);
    playButton.setTooltip (isPlaying ? TRANS ("停止播放") : TRANS ("播放"));

    // 录音期间固定轨道与保存位置，避免与正在写入的文件不一致
    chooseFolderButton.setEnabled (! isRecording);

    for (auto& lane : lanes)
    {
        lane->combo->setEnabled (! isRecording);
        lane->removeButton->setEnabled (! isRecording && lanes.size() > 1);
    }

    addLaneButton.setEnabled (! isRecording && static_cast<int> (lanes.size()) < maxLanes);

    if (statusText.isNotEmpty())
        statusLabel.setText (statusText, juce::dontSendNotification);
}

//==============================================================================
void RecordingPanelComponent::layoutLanes()
{
    const int count = juce::jmax (1, static_cast<int> (lanes.size()));
    const int viewWidth = juce::jmax (200, laneViewport.getMaximumVisibleWidth());
    const int available = juce::jmax (120, laneViewport.getHeight() - 2);
    const int laneHeight = juce::jmax (108, available / count);

    laneHolder.setSize (viewWidth, laneHeight * count);

    for (int i = 0; i < count; ++i)
    {
        auto& lane = *lanes[static_cast<size_t> (i)];

        auto row = juce::Rectangle<int> (0, i * laneHeight, viewWidth, laneHeight).reduced (2, 3);

        // 左侧：轨道名 + 轨道选择 + 删除按钮
        auto leftColumn = row.removeFromLeft (170);
        row.removeFromLeft (6);

        lane.caption->setBounds (leftColumn.removeFromTop (18));
        leftColumn.removeFromTop (4);

        auto comboRow = leftColumn.removeFromTop (24);
        lane.removeButton->setBounds (comboRow.removeFromRight (24));
        comboRow.removeFromRight (4);
        lane.combo->setBounds (comboRow);

        leftColumn.removeFromTop (6);
        lane.levelMeter->setBounds (leftColumn.removeFromTop (16));

        lane.waveform->setBounds (row);
    }
}

//==============================================================================
void RecordingPanelComponent::resized()
{
    auto bounds = getLocalBounds().reduced (12, 10);

    // 所有操作按钮与目录选择固定在底部
    auto bottomRow = bounds.removeFromBottom (40);
    recordButton.setBounds (bottomRow.removeFromLeft (40));
    bottomRow.removeFromLeft (8);
    playButton.setBounds (bottomRow.removeFromLeft (40));
    bottomRow.removeFromLeft (12);
    addLaneButton.setBounds (bottomRow.removeFromLeft (96));
    bottomRow.removeFromLeft (12);

    folderCaption.setBounds (bottomRow.removeFromLeft (52));
    chooseFolderButton.setBounds (bottomRow.removeFromRight (64));
    bottomRow.removeFromRight (6);
    folderLabel.setBounds (bottomRow);

    bounds.removeFromBottom (6);
    statusLabel.setBounds (bounds.removeFromBottom (20));
    bounds.removeFromBottom (4);

    laneViewport.setBounds (bounds);

    layoutLanes();
}

} // namespace minimixer
