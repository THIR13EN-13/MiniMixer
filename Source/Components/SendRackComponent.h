#pragma once

#include <JuceHeader.h>
#include "CompactScrollBar.h"
#include <memory>
#include <vector>

namespace minimixer
{

class SendEditorPanel;

/** 通道条内的发送列表：目标选择、横向电平条和拖动排序。 */
class SendRackComponent  : public juce::Component,
                           public juce::DragAndDropTarget
{
public:
    struct Target
    {
        int targetTrackIndex = -1;
        int targetSlotIndex = -1;
        /** 0 = 轨道；1 = 物理设备输出；5 = ASIOVADPRO。 */
        int outputDeviceTarget = 0;
        int outputChannelOffset = 0;
        juce::String label;
        juce::String asioVadProOutputDeviceId;

        bool matches (const Target& other) const noexcept
        {
            return targetTrackIndex == other.targetTrackIndex
                   && targetSlotIndex == other.targetSlotIndex
                   && outputDeviceTarget == other.outputDeviceTarget
                   && outputChannelOffset == other.outputChannelOffset
                   && asioVadProOutputDeviceId == other.asioVadProOutputDeviceId;
        }
    };

    struct Entry
    {
        Target target;
        float gainDb = -6.0f;
        float pan = 0.0f;
        bool blocked = false;
        bool enabled = true;
    };

    class Listener
    {
    public:
        virtual ~Listener() = default;

        virtual void sendAddRequested (int trackIndex, const Target& target) = 0;
        virtual void sendTargetChanged (int trackIndex, int sendIndex, const Target& target) = 0;
        virtual void sendLevelChanged (int trackIndex, int sendIndex, float gainDb) = 0;
        virtual void sendPanChanged (int trackIndex, int sendIndex, float pan) = 0;
        virtual void sendEnableChanged (int trackIndex, int sendIndex, bool enabled) = 0;
        virtual void sendOrderChanged (int trackIndex, int fromIndex, int toIndex) = 0;
        virtual void sendDeleteRequested (int trackIndex, int sendIndex) = 0;
    };

    SendRackComponent();
    ~SendRackComponent() override;

    void setTrackIndex (int newTrackIndex) noexcept { trackIndex = newTrackIndex; }
    void setTargetOptions (const std::vector<Target>& newOptions);
    void setEntries (const std::vector<Entry>& newEntries);
    void setSettingsLocked (bool locked);

    void addListener (Listener* listener) { listeners.add (listener); }
    void removeListener (Listener* listener) { listeners.remove (listener); }

    void resized() override;
    bool keyPressed (const juce::KeyPress& key) override;

    bool isInterestedInDragSource (const SourceDetails& details) override;
    void itemDragEnter (const SourceDetails& details) override;
    void itemDragMove (const SourceDetails& details) override;
    void itemDragExit (const SourceDetails& details) override;
    void itemDropped (const SourceDetails& details) override;

private:
    class Row;

    void rebuildRows();
    void updateRowData();
    void showAddMenu();
    void showRowMenu (int rowIndex, juce::Point<int> screenPosition);
    void requestMove (int fromIndex, int toIndex);
    bool isTargetUsed (const Target& target) const;
    int getRowIndexAtPoint (juce::Point<int> position) const;
    void updateDropTarget (int rowIndex);

    int trackIndex = -1;
    std::vector<Target> targetOptions;
    std::vector<Entry> entries;
    std::vector<std::unique_ptr<Row>> rows;
    std::unique_ptr<SendEditorPanel> editorPanel;
    bool settingsLocked = false;
    bool updatingUi = false;
    int dropTargetRow = -1;

    juce::Viewport viewport;
    CompactScrollBar scrollBar { viewport.getVerticalScrollBar() };
    juce::Component content;
    juce::TextButton addButton { TRANS ("＋") };
    juce::ListenerList<Listener> listeners;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SendRackComponent)
};

} // namespace minimixer
