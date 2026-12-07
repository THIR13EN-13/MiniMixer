/*
  ==============================================================================

    PluginManagerComponent.cpp

  ==============================================================================
*/

#include "PluginManagerComponent.h"
#include "PluginRegistry.h"
#include "../Settings/AppSettings.h"
#include "../LookAndFeel/MixerLookAndFeel.h"

#include <algorithm>

namespace minimixer
{

namespace
{

//==============================================================================
/** 比较两个 PluginDescription 以按指定列排序。 */
struct PluginSorter
{
    int  column;
    bool forwards;

    bool operator() (const juce::PluginDescription& a,
                     const juce::PluginDescription& b) const
    {
        int cmp = 0;

        switch (column)
        {
            case PluginManagerComponent::colName:         cmp = a.name.compare (b.name); break;
            case PluginManagerComponent::colManufacturer: cmp = a.manufacturerName.compare (b.manufacturerName); break;
            case PluginManagerComponent::colCategory:     cmp = a.category.compare (b.category); break;
            default:                                      cmp = a.name.compare (b.name); break;
        }

        if (cmp == 0)
            cmp = a.name.compare (b.name);

        return forwards ? (cmp < 0) : (cmp > 0);
    }
};

//==============================================================================
/** 表头“全部启用 / 全部禁用”三态复选框。

    覆盖在“启用”列表头之上：全部启用画勾、部分启用画横线、全部禁用为空框。
    位置随列拖动/调整宽度由 PluginManagerComponent::layoutSelectAllToggle() 更新；
    点击语义为“不是全部启用 → 全部启用，否则 → 全部禁用”。
*/
class EnableAllToggle final : public juce::Component,
                              public juce::SettableTooltipClient
{
public:
    EnableAllToggle()
    {
        setTooltip (TRANS ("启用或禁用所有插件"));
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
    }

    std::function<bool()> areAllEnabled;
    std::function<bool()> isAnyEnabled;
    std::function<void()> onToggle;

    void paint (juce::Graphics& g) override
    {
        // 与行内 ToggleButton 的勾选框位置一致（左侧内缩 4px、居中垂直）
        constexpr int boxSize = 15;
        const auto box = juce::Rectangle<int> (4, (getHeight() - boxSize) / 2,
                                               boxSize, boxSize);

        // 纯色块复选框，不绘制外框
        g.setColour (MixerLookAndFeel::getElevatedColour());
        g.fillRoundedRectangle (box.toFloat(), 3.0f);

        const bool all = areAllEnabled != nullptr && areAllEnabled();
        const bool any = all || (isAnyEnabled != nullptr && isAnyEnabled());

        g.setColour (MixerLookAndFeel::getAccentColour());

        if (all)
        {
            juce::Path tick;
            tick.startNewSubPath ((float) box.getX() + 3.0f, (float) box.getCentreY() + 1.0f);
            tick.lineTo ((float) box.getX() + 6.0f, (float) box.getBottom() - 3.0f);
            tick.lineTo ((float) box.getRight() - 3.0f, (float) box.getY() + 3.0f);
            g.strokePath (tick, juce::PathStrokeType (1.6f));
        }
        else if (any)
        {
            g.fillRect (box.withSizeKeepingCentre (box.getWidth() - 8, 2));
        }
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        if (getLocalBounds().contains (e.getPosition()) && onToggle != nullptr)
            onToggle();
    }
};

//==============================================================================
/** 扫描目录编辑器：列出内置默认目录（只读）+ 用户自定义目录（可增删）。 */
class ScanPathsEditorContent final : public juce::Component,
                                     private juce::ListBoxModel
{
public:
    ScanPathsEditorContent()
    {
        titleLabel.setText (TRANS ("扫描目录"), juce::dontSendNotification);
        titleLabel.setFont (juce::Font (juce::FontOptions (14.0f)).boldened());
        titleLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getTextColour());
        addAndMakeVisible (titleLabel);

        addButton.setButtonText (TRANS ("添加文件夹..."));
        addButton.onClick = [this] { addFolder(); };
        addAndMakeVisible (addButton);

        removeButton.setButtonText (TRANS ("移除所选"));
        removeButton.onClick = [this] { removeSelected(); };
        removeButton.setEnabled (false);
        addAndMakeVisible (removeButton);

        list.setModel (this);
        list.setColour (juce::ListBox::backgroundColourId, MixerLookAndFeel::getBackgroundColour());
        list.setColour (juce::ListBox::outlineColourId, juce::Colours::transparentBlack);
        list.setOutlineThickness (0);
        addAndMakeVisible (list);

        refresh();
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (MixerLookAndFeel::getBackgroundColour());
    }

    void resized() override
    {
        auto bounds = getLocalBounds().reduced (8);

        auto header = bounds.removeFromTop (26);
        removeButton.setBounds (header.removeFromRight (110));
        header.removeFromRight (8);
        addButton.setBounds (header.removeFromRight (120));
        titleLabel.setBounds (header);

        bounds.removeFromTop (6);
        list.setBounds (bounds);
    }

    //==========================================================================
    // ListBoxModel
    int getNumRows() override { return items.size(); }

    void paintListBoxItem (int rowNumber, juce::Graphics& g,
                           int width, int height, bool rowIsSelected) override
    {
        if (rowIsSelected)
            g.fillAll (MixerLookAndFeel::getAccentColour().withAlpha (0.25f));

        if (! juce::isPositiveAndBelow (rowNumber, items.size()))
            return;

        g.setColour (MixerLookAndFeel::getTextColour());
        g.setFont (juce::Font (juce::FontOptions (14.0f)));

        juce::String text = items[rowNumber].path;
        if (! items[rowNumber].removable)
            text += "  (" + TRANS ("默认") + ")";

        g.drawText (text, 4, 0, width - 8, height,
                    juce::Justification::centredLeft, true);
    }

    void selectedRowsChanged (int) override { refreshRemoveButton(); }

private:
    struct Item
    {
        juce::String path;
        bool         removable;   // 仅自定义目录可移除，默认目录为只读内置
    };

    //==========================================================================
    // 依据 PluginRegistry 当前的自定义目录重建显示列表。
    void refresh()
    {
        const auto defaultPaths = PluginRegistry::getInstance().getVST3DefaultSearchPath();
        const auto customPaths  = PluginRegistry::getInstance().getCustomScanPaths();

        items.clearQuick();

        for (int i = 0; i < defaultPaths.getNumPaths(); ++i)
            items.add ({ defaultPaths[i].getFullPathName(), false });

        for (int i = 0; i < customPaths.getNumPaths(); ++i)
        {
            bool isDefault = false;

            for (int j = 0; j < defaultPaths.getNumPaths(); ++j)
                if (defaultPaths[j].getFullPathName() == customPaths[i].getFullPathName())
                { isDefault = true; break; }

            if (! isDefault)
                items.add ({ customPaths[i].getFullPathName(), true });
        }

        list.updateContent();
        list.deselectAllRows();
        refreshRemoveButton();
    }

    void refreshRemoveButton()
    {
        const int row = list.getSelectedRow();
        removeButton.setEnabled (juce::isPositiveAndBelow (row, items.size()) && items[row].removable);
    }

    void addFolder()
    {
        chooser = std::make_shared<juce::FileChooser> (
            TRANS ("添加 VST3 扫描文件夹"),
            juce::File::getSpecialLocation (juce::File::userHomeDirectory),
            juce::String());

        auto* rawPtr = chooser.get();

        chooser->launchAsync (
            juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
            [this, rawPtr] (const juce::FileChooser&)
            {
                const auto dir = rawPtr->getResult();

                if (dir.isDirectory())
                {
                    PluginRegistry::getInstance().addScanPath (dir);
                    refresh();
                }
            });
    }

    void removeSelected()
    {
        const int row = list.getSelectedRow();

        if (juce::isPositiveAndBelow (row, items.size()) && items[row].removable)
        {
            PluginRegistry::getInstance().removeScanPath (juce::File (items[row].path));
            refresh();
        }
    }

    //==========================================================================
    juce::Array<Item>                items;
    juce::ListBox                    list;
    juce::Label                      titleLabel;
    juce::TextButton                 addButton;
    juce::TextButton                 removeButton;
    std::shared_ptr<juce::FileChooser> chooser;
};

} // anonymous namespace

//==============================================================================
PluginManagerComponent::PluginManagerComponent()
    : table ("plugins")
{
    table.onContextMenu = [this] (int row, juce::Point<int> screenPos)
    {
        showRowContextMenu (row, screenPos);
    };

    // —— 扫描目录（常驻顶部） ——
    scanPathsPanel = std::make_unique<ScanPathsEditorContent>();
    addAndMakeVisible (*scanPathsPanel);

    // —— 工具栏 ——
    optionsButton.setButtonText (TRANS ("选项"));
    optionsButton.onClick = [this] { showOptionsMenu(); };
    addAndMakeVisible (optionsButton);

    cancelButton.setButtonText (TRANS ("取消"));
    cancelButton.onClick = [this] { cancelScan(); };
    cancelButton.setVisible (false);
    addAndMakeVisible (cancelButton);

    // 搜索框匹配名称 / 厂商 / 类别
    filterEditor.setFont (juce::Font (juce::FontOptions (14.0f)));
    filterEditor.setTextToShowWhenEmpty (TRANS ("搜索插件..."),
                                         MixerLookAndFeel::getTextColour().withAlpha (0.5f));
    filterEditor.onTextChange = [this] { refreshList(); };
    addAndMakeVisible (filterEditor);

    // —— 插件表格 ——
    table.getHeader().addColumn (juce::String(),                PluginManagerComponent::colEnabled,
                                 28, 24, 40, juce::TableHeaderComponent::notResizable);
    table.getHeader().addColumn (TRANS ("名称"),                PluginManagerComponent::colName,
                                 260, 120, 900, juce::TableHeaderComponent::defaultFlags);
    table.getHeader().addColumn (TRANS ("厂商"),        PluginManagerComponent::colManufacturer,
                                 160,  80, 600, juce::TableHeaderComponent::defaultFlags);
    table.getHeader().addColumn (TRANS ("类别"),            PluginManagerComponent::colCategory,
                                 160,  80, 600, juce::TableHeaderComponent::defaultFlags);
    table.getHeader().setSortColumnId (PluginManagerComponent::colName, true);

    table.setModel (this);
    table.setMultipleSelectionEnabled (true);
    addAndMakeVisible (table);

    // 表头“启用”列的三态全选复选框（覆盖在列表头之上）。
    auto toggle = std::make_unique<EnableAllToggle>();
    toggle->areAllEnabled = [this] { return areAllPluginsEnabled(); };
    toggle->isAnyEnabled  = [this] { return isAnyPluginEnabled(); };
    toggle->onToggle      = [this] { setAllPluginsEnabled (! areAllPluginsEnabled()); };
    selectAllToggle = std::move (toggle);
    table.addAndMakeVisible (*selectAllToggle);

    // 列被拖动/改宽后重新对齐表头复选框。
    table.getHeader().addListener (this);

    // —— 状态栏 ——
    scanStatusLabel.setFont (juce::Font (juce::FontOptions (14.0f)));
    scanStatusLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getTextColour());
    scanStatusLabel.setJustificationType (juce::Justification::centredLeft);
    scanStatusLabel.setText (TRANS ("就绪"), juce::dontSendNotification);
    addAndMakeVisible (scanStatusLabel);

    PluginRegistry::getInstance().getKnownPluginList().addChangeListener (this);

    refreshList();
    startTimer (scanStatusTimerMs);
    setSize (760, 520);
}

//==============================================================================
PluginManagerComponent::~PluginManagerComponent()
{
    table.getHeader().removeListener (this);
    PluginRegistry::getInstance().getKnownPluginList().removeChangeListener (this);
    stopTimer();
}

//==============================================================================
void PluginManagerComponent::paint (juce::Graphics& g)
{
    g.fillAll (MixerLookAndFeel::getBackgroundColour());
}

//==============================================================================
void PluginManagerComponent::resized()
{
    auto bounds = getLocalBounds().reduced (8);

    if (scanPathsPanel != nullptr)
    {
        const int panelHeight = juce::jlimit (110, 180, getHeight() / 4);
        scanPathsPanel->setBounds (bounds.removeFromTop (panelHeight));
        bounds.removeFromTop (8);
    }

    auto toolbar = bounds.removeFromTop (28);
    const int gap = 8;

    optionsButton.setBounds (toolbar.removeFromLeft (100));
    toolbar.removeFromLeft (gap);
    cancelButton.setBounds (toolbar.removeFromLeft (80));
    toolbar.removeFromLeft (gap);

    filterEditor.setBounds (toolbar);

    bounds.removeFromTop (8);

    scanStatusLabel.setBounds (bounds.removeFromBottom (22));
    bounds.removeFromBottom (4);

    table.setBounds (bounds);
    layoutSelectAllToggle();

    // 名称列自动填充剩余宽度；禁用横向滚动，避免底部出现横向滚动条
    const int fixedWidth = 28 + 160 + 160;
    table.getHeader().setColumnWidth (PluginManagerComponent::colName,
                                      juce::jmax (120, table.getVisibleContentWidth() - fixedWidth));
    table.setMinimumContentWidth (0);
    table.getHorizontalScrollBar().setVisible (false);

    // 列宽变化后重建行内控件，保证勾选框与表头复选框列位置一致
    table.updateContent();
    layoutSelectAllToggle();
}

//==============================================================================
int PluginManagerComponent::getNumRows()
{
    return cachedTypes.size();
}

//==============================================================================
void PluginManagerComponent::paintRowBackground (juce::Graphics& g, int rowNumber, int width, int height,
                                                 bool rowIsSelected)
{
    // 始终铺满行背景，避免露出底层列表底色导致配色不统一
    if (rowIsSelected)
        g.fillAll (MixerLookAndFeel::getAccentColour().withAlpha (0.18f));
    else
        g.fillAll (rowNumber % 2 == 1 ? MixerLookAndFeel::getSurfaceColour().withAlpha (0.35f)
                                      : MixerLookAndFeel::getBackgroundColour());
}

//==============================================================================
void PluginManagerComponent::paintCell (juce::Graphics& g, int rowNumber, int columnId,
                                        int width, int height, bool rowIsSelected)
{
    if (! juce::isPositiveAndBelow (rowNumber, cachedTypes.size()))
        return;

    const auto& desc = cachedTypes.getReference (rowNumber);
    const bool enabled = isPluginEnabled (rowNumber);

    g.setColour (enabled ? MixerLookAndFeel::getTextColour()
                         : MixerLookAndFeel::getTextColour().withAlpha (0.35f));
    g.setFont (juce::Font (juce::FontOptions (14.0f)));

    juce::String text;

    switch (columnId)
    {
        case PluginManagerComponent::colName:         text = desc.name; break;
        case PluginManagerComponent::colManufacturer: text = desc.manufacturerName; break;
        case PluginManagerComponent::colCategory:     text = desc.category; break;
        default: return;
    }

    g.drawText (text, 4, 0, width - 8, height,
                juce::Justification::centredLeft, true);
}

//==============================================================================
void PluginManagerComponent::cellClicked (int rowNumber, int columnId, const juce::MouseEvent&)
{
    juce::ignoreUnused (rowNumber, columnId);
}

//==============================================================================
juce::Component* PluginManagerComponent::refreshComponentForCell (int rowNumber, int columnId,
                                                                 bool isRowSelected,
                                                                 juce::Component* existingComponentToUpdate)
{
    if (columnId != PluginManagerComponent::colEnabled)
        return nullptr;

    auto* toggle = dynamic_cast<juce::ToggleButton*> (existingComponentToUpdate);

    if (toggle == nullptr)
        toggle = new juce::ToggleButton();

    toggle->setToggleState (isPluginEnabled (rowNumber), juce::dontSendNotification);
    toggle->setTooltip (TRANS ("启用或禁用此插件"));
    toggle->onClick = [this, rowNumber, toggle]
    {
        setPluginEnabled (rowNumber, toggle->getToggleState());
    };

    return toggle;
}

//==============================================================================
int PluginManagerComponent::getColumnAutoSizeWidth (int columnId)
{
    switch (columnId)
    {
        case PluginManagerComponent::colEnabled:      return 28;
        case PluginManagerComponent::colCategory:     return 160;
        case PluginManagerComponent::colManufacturer: return 160;
        case PluginManagerComponent::colName:
        default:
        {
            int widest = 120;

            for (const auto& d : cachedTypes)
            {
                const auto textWidth = juce::GlyphArrangement::getStringWidthInt (
                    juce::Font (juce::FontOptions (14.0f)), d.name);
                widest = juce::jmax (widest, textWidth + 48);
            }

            return widest;
        }
    }
}

//==============================================================================
void PluginManagerComponent::sortOrderChanged (int newSortColumnId, bool isForwards)
{
    currentSortColumn   = newSortColumnId;
    currentSortForwards = isForwards;
    table.getHeader().setSortColumnId (newSortColumnId, isForwards);

    resortCachedTypes();
    table.updateContent();
}

//==============================================================================
void PluginManagerComponent::backgroundClicked (const juce::MouseEvent&)
{
    table.deselectAllRows();
}

//==============================================================================
void PluginManagerComponent::changeListenerCallback (juce::ChangeBroadcaster* source)
{
    if (source != &PluginRegistry::getInstance().getKnownPluginList())
        return;

    refreshList();
}

//==============================================================================
void PluginManagerComponent::refreshList()
{
    const auto all   = PluginRegistry::getInstance().getKnownPluginList().getTypes();
    const auto query = filterEditor.getText().trim();

    auto matchesFilter = [&query] (const juce::PluginDescription& desc)
    {
        if (query.isEmpty())
            return true;

        return desc.name.containsIgnoreCase (query)
            || desc.manufacturerName.containsIgnoreCase (query)
            || desc.category.containsIgnoreCase (query);
    };

    cachedTypes.clearQuick();

    for (const auto& d : all)
        if (matchesFilter (d))
            cachedTypes.add (d);

    resortCachedTypes();
    table.updateContent();
    updateSelectAllToggle();
}

//==============================================================================
void PluginManagerComponent::resortCachedTypes()
{
    if (cachedTypes.isEmpty())
        return;

    PluginSorter sorter { currentSortColumn, currentSortForwards };
    std::sort (cachedTypes.begin(), cachedTypes.end(), sorter);
}

//==============================================================================
void PluginManagerComponent::showOptionsMenu()
{
    if (PluginRegistry::getInstance().isScanThreadRunning())
        return;

    enum MenuIds
    {
        idScan = 1,
        idRescanFailed,
        idFullRescan,
        idRemoveSelected,
        idRemoveAll,
        idApplyPedal,
        idDontApplyPedal
    };

    juce::PopupMenu menu;

    menu.addItem (idScan,         TRANS ("扫描"));
    menu.addItem (idRescanFailed, TRANS ("重新扫描失败的插件"));
    menu.addItem (idFullRescan,   TRANS ("完全重新扫描"));
    menu.addSeparator();

    const bool anySelected = table.getSelectedRows().size() > 0;
    const bool anyRows     = cachedTypes.size() > 0;

    menu.addItem (idRemoveSelected, TRANS ("移除所选插件"), anySelected);
    menu.addItem (idRemoveAll,      TRANS ("移除所有插件"), anyRows);
    menu.addSeparator();

    bool applyPedal = true;

    if (auto* props = AppSettings::getInstance().getPropertiesFile())
        applyPedal = props->getBoolValue ("minixer_applyDeadMansPedal", true);

    menu.addItem (idApplyPedal,    TRANS ("启用失能踏板"), true, applyPedal);
    menu.addItem (idDontApplyPedal, TRANS ("不启用失能踏板"), true, ! applyPedal);

    // 独立应用中 JUCE 关闭了模态循环，须使用异步菜单 API。
    // 显式以鼠标指针位置为锚点，避免菜单贴到 Options 按钮上。
    const auto mousePos = juce::Desktop::getInstance().getMainMouseSource()
                              .getScreenPosition().roundToInt();
    auto menuOptions = juce::PopupMenu::Options()
                           .withTargetScreenArea (juce::Rectangle<int> (mousePos.x, mousePos.y, 1, 1));

    menu.showMenuAsync (menuOptions, [this] (int chosen)
    {
        auto setPedal = [] (bool apply)
        {
            if (auto* props = AppSettings::getInstance().getPropertiesFile())
                props->setValue ("minixer_applyDeadMansPedal", apply);
        };

        switch (chosen)
        {
            case idScan:
                PluginRegistry::getInstance().startAsyncScan (true,
                                                              PluginRegistry::ScanMode::incremental);
                break;
            case idRescanFailed:
                PluginRegistry::getInstance().startAsyncScan (true,
                                                              PluginRegistry::ScanMode::retryFailed);
                break;
            case idFullRescan:
                PluginRegistry::getInstance().startAsyncScan (true,
                                                              PluginRegistry::ScanMode::fullRescan);
                break;
            case idRemoveSelected:  removeSelectedPlugins(); break;
            case idRemoveAll:       removeAllPlugins();      break;
            case idApplyPedal:      setPedal (true);         break;
            case idDontApplyPedal:  setPedal (false);        break;
            default: break;
        }
    });
}

//==============================================================================
void PluginManagerComponent::cancelScan()
{
    PluginRegistry::getInstance().cancelAsyncScan();
}

//==============================================================================
void PluginManagerComponent::showRowContextMenu (int rowNumber, juce::Point<int> screenPos)
{
    if (! juce::isPositiveAndBelow (rowNumber, cachedTypes.size()))
        return;

    enum MenuIds
    {
        idToggleRow = 1,
        idEnableSelected,
        idDisableSelected,
        idEnableManufacturer,
        idDisableManufacturer,
        idEnableCategory,
        idDisableCategory,
        idEnableFiltered,
        idDisableFiltered,
        idRemove,
        idShowFolder
    };

    const auto& desc         = cachedTypes.getReference (rowNumber);
    const bool  enabled      = isPluginEnabled (rowNumber);
    const auto  manufacturer = desc.manufacturerName.trim();
    const auto  category     = desc.category.trim();

    const int  numSelected    = table.getSelectedRows().size();
    const bool batchSelection = numSelected > 1 && table.isRowSelected (rowNumber);

    juce::PopupMenu menu;

    if (batchSelection)
    {
        menu.addItem (idEnableSelected,
                      juce::String (TRANS ("启用所选")) + " (" + juce::String (numSelected) + ")");
        menu.addItem (idDisableSelected,
                      juce::String (TRANS ("禁用所选")) + " (" + juce::String (numSelected) + ")");
    }
    else
    {
        menu.addItem (idToggleRow, enabled ? TRANS ("禁用") : TRANS ("启用"));
    }

    menu.addSeparator();

    juce::PopupMenu manufacturerMenu;
    manufacturerMenu.addItem (idEnableManufacturer,  TRANS ("启用此厂商的所有插件"),  manufacturer.isNotEmpty());
    manufacturerMenu.addItem (idDisableManufacturer, TRANS ("禁用此厂商的所有插件"), manufacturer.isNotEmpty());

    juce::PopupMenu categoryMenu;
    categoryMenu.addItem (idEnableCategory,  TRANS ("启用此类别的所有插件"),  category.isNotEmpty());
    categoryMenu.addItem (idDisableCategory, TRANS ("禁用此类别的所有插件"), category.isNotEmpty());

    menu.addSubMenu (TRANS ("按厂商"), manufacturerMenu, manufacturer.isNotEmpty());
    menu.addSubMenu (TRANS ("按类别"), categoryMenu, category.isNotEmpty());
    menu.addSeparator();

    menu.addItem (idEnableFiltered,  TRANS ("启用所有筛选出的插件"),  ! cachedTypes.isEmpty());
    menu.addItem (idDisableFiltered, TRANS ("禁用所有筛选出的插件"), ! cachedTypes.isEmpty());
    menu.addSeparator();

    menu.addItem (idRemove, TRANS ("移除插件"));
    menu.addItem (idShowFolder, TRANS ("在文件管理器中显示文件夹"));

    // 独立应用中 JUCE 关闭了模态循环，须使用异步菜单 API。
    // 目标区域必须是鼠标处的 1×1 矩形：Rectangle(Point, Point) 是“两角点”
    // 构造函数，传 (0,0) 会得到一个从屏幕左上角到光标的巨大区域，
    // 菜单会被摆到屏幕最左侧。
    menu.showMenuAsync (juce::PopupMenu::Options ()
                            .withMinimumWidth (180)
                            .withTargetScreenArea (juce::Rectangle<int> (screenPos.x, screenPos.y, 1, 1)),
                        [this, rowNumber, enabled, manufacturer, category] (int chosen)
    {
        if (! juce::isPositiveAndBelow (rowNumber, cachedTypes.size()))
            return;

        switch (chosen)
        {
            case idToggleRow:
                setPluginEnabled (rowNumber, ! enabled);
                break;
            case idEnableSelected:      setSelectedPluginsEnabled (true);  break;
            case idDisableSelected:     setSelectedPluginsEnabled (false); break;
            case idEnableManufacturer:  setPluginsEnabledMatchingField (true,  colManufacturer, manufacturer); break;
            case idDisableManufacturer: setPluginsEnabledMatchingField (false, colManufacturer, manufacturer); break;
            case idEnableCategory:      setPluginsEnabledMatchingField (true,  colCategory, category); break;
            case idDisableCategory:     setPluginsEnabledMatchingField (false, colCategory, category); break;
            case idEnableFiltered:      setFilteredPluginsEnabled (true);  break;
            case idDisableFiltered:     setFilteredPluginsEnabled (false); break;
            case idRemove:
            {
                const auto id = cachedTypes.getReference (rowNumber).createIdentifierString();
                auto& known = PluginRegistry::getInstance().getKnownPluginList();

                for (auto& d : known.getTypes())
                    if (d.createIdentifierString() == id)
                        known.removeType (d);

                known.sendChangeMessage(); // 触发 refreshList
                PluginRegistry::getInstance().saveList();
                break;
            }
            case idShowFolder:
                juce::File (cachedTypes.getReference (rowNumber).fileOrIdentifier)
                    .getParentDirectory()
                    .startAsProcess();
                break;
            default: break;
        }
    });
}

//==============================================================================
void PluginManagerComponent::removeSelectedPlugins()
{
    auto& known = PluginRegistry::getInstance().getKnownPluginList();
    juce::StringArray ids;

    const auto selectedRows = table.getSelectedRows();

    for (int i = 0; i < selectedRows.size(); ++i)
    {
        const int sel = selectedRows[i];

        if (juce::isPositiveAndBelow (sel, cachedTypes.size()))
            ids.add (cachedTypes.getReference (sel).createIdentifierString());
    }

    if (ids.isEmpty())
        return;

    for (auto& d : known.getTypes())
    {
        if (ids.contains (d.createIdentifierString()))
            known.removeType (d);
    }

    known.sendChangeMessage();
    PluginRegistry::getInstance().saveList();
}

//==============================================================================
void PluginManagerComponent::removeAllPlugins()
{
    auto& known = PluginRegistry::getInstance().getKnownPluginList();
    known.clear();
    known.sendChangeMessage();
    PluginRegistry::getInstance().saveList();
}

//==============================================================================
bool PluginManagerComponent::isPluginEnabled (int rowNumber) const
{
    if (! juce::isPositiveAndBelow (rowNumber, cachedTypes.size()))
        return true;

    return PluginRegistry::getInstance().isPluginEnabled (
        cachedTypes.getReference (rowNumber).createIdentifierString());
}

//==============================================================================
void PluginManagerComponent::setPluginEnabled (int rowNumber, bool enabled)
{
    if (! juce::isPositiveAndBelow (rowNumber, cachedTypes.size()))
        return;

    PluginRegistry::getInstance().setPluginEnabled (
        cachedTypes.getReference (rowNumber).createIdentifierString(), enabled);

    syncEnableToggles();
    table.repaint();
    updateSelectAllToggle();
}

//==============================================================================
void PluginManagerComponent::setPluginsEnabled (const juce::Array<juce::PluginDescription>& descriptions,
                                                bool enabled)
{
    if (descriptions.isEmpty())
        return;

    auto& registry = PluginRegistry::getInstance();

    for (const auto& desc : descriptions)
        registry.setPluginEnabled (desc.createIdentifierString(), enabled);

    syncEnableToggles();
    table.repaint();
    updateSelectAllToggle();
}

//==============================================================================
void PluginManagerComponent::setSelectedPluginsEnabled (bool enabled)
{
    const auto rows = table.getSelectedRows();
    juce::Array<juce::PluginDescription> targets;

    for (int i = 0; i < rows.size(); ++i)
        if (juce::isPositiveAndBelow (rows[i], cachedTypes.size()))
            targets.add (cachedTypes.getReference (rows[i]));

    setPluginsEnabled (targets, enabled);
}

//==============================================================================
void PluginManagerComponent::setAllPluginsEnabled (bool enabled)
{
    setPluginsEnabled (PluginRegistry::getInstance().getKnownPluginList().getTypes(), enabled);
}

//==============================================================================
void PluginManagerComponent::setFilteredPluginsEnabled (bool enabled)
{
    setPluginsEnabled (cachedTypes, enabled);
}

//==============================================================================
void PluginManagerComponent::setPluginsEnabledMatchingField (bool enabled, int columnId,
                                                             const juce::String& value)
{
    if (value.isEmpty())
        return;

    juce::Array<juce::PluginDescription> targets;
    const auto all = PluginRegistry::getInstance().getKnownPluginList().getTypes();

    for (const auto& desc : all)
    {
        const auto& fieldValue = (columnId == colManufacturer) ? desc.manufacturerName
                                                               : desc.category;

        if (fieldValue.trim().equalsIgnoreCase (value))
            targets.add (desc);
    }

    setPluginsEnabled (targets, enabled);
}

//==============================================================================
bool PluginManagerComponent::areAllPluginsEnabled() const
{
    auto& registry = PluginRegistry::getInstance();
    const auto types = registry.getKnownPluginList().getTypes();

    if (types.isEmpty())
        return false;

    for (const auto& desc : types)
        if (! registry.isPluginEnabled (desc.createIdentifierString()))
            return false;

    return true;
}

//==============================================================================
bool PluginManagerComponent::isAnyPluginEnabled() const
{
    auto& registry = PluginRegistry::getInstance();

    for (const auto& desc : registry.getKnownPluginList().getTypes())
        if (registry.isPluginEnabled (desc.createIdentifierString()))
            return true;

    return false;
}

//==============================================================================
void PluginManagerComponent::layoutSelectAllToggle()
{
    if (selectAllToggle == nullptr)
        return;

    auto& header = table.getHeader();
    const int index = header.getIndexOfColumnId (PluginManagerComponent::colEnabled, true);

    if (index < 0)
    {
        selectAllToggle->setVisible (false);
        return;
    }

    const auto columnArea = header.getColumnPosition (index)
                                  .translated (header.getX(), header.getY());

    const bool usable = columnArea.getWidth() > 0 && columnArea.getHeight() > 0;
    selectAllToggle->setVisible (usable);

    if (usable)
    {
        selectAllToggle->setBounds (columnArea);
        selectAllToggle->toFront (false);
    }
}

//==============================================================================
void PluginManagerComponent::updateSelectAllToggle()
{
    if (selectAllToggle != nullptr)
        selectAllToggle->repaint();
}

//==============================================================================
void PluginManagerComponent::syncEnableToggles()
{
    for (int row = 0; row < cachedTypes.size(); ++row)
    {
        auto* cell = table.getCellComponent (PluginManagerComponent::colEnabled, row);

        if (auto* toggle = dynamic_cast<juce::ToggleButton*> (cell))
            toggle->setToggleState (isPluginEnabled (row), juce::dontSendNotification);
    }
}

//==============================================================================
void PluginManagerComponent::tableColumnsChanged (juce::TableHeaderComponent*)
{
    layoutSelectAllToggle();
}

//==============================================================================
void PluginManagerComponent::tableColumnsResized (juce::TableHeaderComponent*)
{
    layoutSelectAllToggle();
}

//==============================================================================
void PluginManagerComponent::tableSortOrderChanged (juce::TableHeaderComponent*)
{
    // 排序不改变列的横向布局，无需重新定位表头复选框。
}

//==============================================================================
void PluginManagerComponent::timerCallback()
{
    auto& reg = PluginRegistry::getInstance();

    // 在消息线程把后台扫描结果应用到 KnownPluginList / 元数据 / 报告。
    reg.pumpScanResults();

    const bool scanning = reg.isScanThreadRunning() || reg.isScanInProgress();

    if (scanning)
    {
        const int total = reg.getScanProgressTotal();
        const int done  = reg.getScanProgressCompleted();
        const auto detail = reg.getScanProgressDetail();

        juce::String text = TRANS ("扫描中");

        if (total > 0)
            text << " " << done << "/" << total;

        if (detail.isNotEmpty())
            text << ": " << detail;

        scanStatusLabel.setText (text, juce::dontSendNotification);
        cancelButton.setVisible (true);
    }
    else
    {
        cancelButton.setVisible (false);
        scanStatusLabel.setText (TRANS ("就绪"), juce::dontSendNotification);
    }

    optionsButton.setEnabled             (! scanning);
    filterEditor.setEnabled              (! scanning);

    // 扫描刚结束时，等待短暂时间确保结果已应用，再弹出报告。
    if (wasScanning && ! reg.isScanInProgress())
        scanReportDelayCounter = 5;

    wasScanning = reg.isScanInProgress();

    if (scanReportDelayCounter > 0)
    {
        --scanReportDelayCounter;

        if (scanReportDelayCounter == 0)
        {
            if (! reg.isScanInProgress() && reg.getLastScanReport().hasUnshownReport)
                showScanReportIfNeeded();
        }
    }
}

//==============================================================================
juce::String PluginManagerComponent::formatScanReport (const PluginScanReport& report)
{
    juce::String text;
    text << TRANS ("扫描完成") << ":\n\n";
    text << TRANS ("扫描文件总数") << ": " << report.totalFiles << "\n";
    text << TRANS ("成功文件数") << ": " << report.successCount << "\n";
    text << TRANS ("新增插件") << ": " << report.newCount << "\n";
    text << TRANS ("更新插件") << ": " << report.updatedCount << "\n";
    text << TRANS ("跳过（未变化的文件）") << ": " << report.skippedCount << "\n";
    text << TRANS ("跳过（黑名单文件）") << ": " << report.blacklistedCount << "\n";
    text << TRANS ("失败文件") << ": " << report.failedCount << "\n";

    if (! report.failedEntries.isEmpty())
    {
        text << "\n" << TRANS ("失败文件") << ":\n";

        constexpr int maxFailedEntriesToShow = 10;
        const int numToShow = juce::jmin (report.failedEntries.size(), maxFailedEntriesToShow);

        for (int i = 0; i < numToShow; ++i)
        {
            const auto& entry = report.failedEntries.getReference (i);
            text << "  " << juce::File (entry.filePath).getFileName()
                 << " - " << entry.reason << "\n";
        }

        if (report.failedEntries.size() > maxFailedEntriesToShow)
        {
            text << "  " << TRANS ("以及另外") << " "
                 << (report.failedEntries.size() - maxFailedEntriesToShow)
                 << " " << TRANS ("个") << "\n";
        }
    }

    if (report.blacklistedCount > 0)
    {
        text << "\n" << TRANS ("已跳过黑名单文件") << ": "
             << report.blacklistedCount << "\n";
        text << TRANS ("选择“选项 > 重新扫描失败的插件”重试。") << "\n";
    }

    return text;
}

//==============================================================================
void PluginManagerComponent::showScanReportIfNeeded()
{
    auto report = PluginRegistry::getInstance().getLastScanReport();

    if (! report.hasUnshownReport)
        return;

    PluginRegistry::getInstance().markLastScanReportAsShown();

    juce::AlertWindow::showMessageBoxAsync (juce::AlertWindow::InfoIcon,
                                            TRANS ("插件扫描报告"),
                                            formatScanReport (report),
                                            TRANS ("确定"));
}

} // namespace minimixer