#pragma once

#include <JuceHeader.h>

namespace minimixer
{

//==============================================================================
/** 插件选择对话框内容组件。

    按厂商分组展示插件，点击厂商标头可展开/收起；支持搜索与清空搜索。
*/
class PluginSelectorComponent  : public juce::Component,
                                 private juce::TextEditor::Listener,
                                 private juce::ListBoxModel
{
public:
    //==============================================================================
    using ResultCallback = std::function<void (juce::PluginDescription)>;

    //==============================================================================
    PluginSelectorComponent (juce::Array<juce::PluginDescription> pluginTypes,
                             const juce::String& currentPluginIdentifier,
                             ResultCallback callback,
                             juce::LookAndFeel* lookAndFeelToUse = nullptr);

    ~PluginSelectorComponent() override;

    /** 选择完成或取消时回调（内嵌到主窗口时由宿主负责移除本组件）。 */
    std::function<void()> onDismiss;

    //==============================================================================
    bool keyPressed (const juce::KeyPress&) override;

    //==============================================================================
    void paint (juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;

private:
    //==============================================================================
    /** 右上角关闭按钮（自绘 X）。 */
    class CloseButton;

    struct Group
    {
        juce::String name;
        juce::Array<int> typeIndices;
    };

    struct Row
    {
        int groupIndex = -1;  // >= 0 → 厂商标头行
        int typeIndex  = -1;  // >= 0 → 插件行

        bool isGroup() const noexcept { return groupIndex >= 0; }
    };

    //==============================================================================
    // juce::TextEditor::Listener
    void textEditorTextChanged (juce::TextEditor&) override;

    //==============================================================================
    // juce::ListBoxModel
    int getNumRows() override;
    void paintListBoxItem (int rowNumber, juce::Graphics& g, int width, int height,
                           bool rowIsSelected) override;
    void listBoxItemClicked (int row, const juce::MouseEvent&) override;
    void listBoxItemDoubleClicked (int row, const juce::MouseEvent&) override;
    void returnKeyPressed (int lastRowSelected) override;

    //==============================================================================
    void applyFilter();
    void rebuildGroups (const juce::String& query);
    void rebuildRows();
    bool isGroupExpanded (const juce::String& groupName) const;
    void toggleGroup (int groupIndex);
    void commitSelection (const juce::PluginDescription& desc);
    const juce::PluginDescription* getPluginDescriptionForRow (int row) const;
    int findRowForCurrentPlugin() const;
    int findFirstPluginRow() const;
    void closeDialog();

    //==============================================================================
    juce::TextEditor searchEditor;
    std::unique_ptr<CloseButton> closeButton;
    juce::ListBox listBox { "PluginSelectorListBox", this };
    juce::Label emptyLabel;

    juce::Array<juce::PluginDescription> allTypes;
    juce::Array<Group> groups;
    juce::Array<Row> rows;
    juce::StringArray expandedGroups;
    juce::String currentIdentifier;
    ResultCallback onResult;

    bool filtering = false;
    bool hasFinished = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginSelectorComponent)
};

} // namespace minimixer
