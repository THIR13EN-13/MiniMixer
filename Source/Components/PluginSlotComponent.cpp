#include "PluginSlotComponent.h"
#include "../LookAndFeel/MixerLookAndFeel.h"

namespace minimixer
{

//==============================================================================
PluginSlotComponent::PluginSlotComponent (int index)
    : slotIndex (index)
{
    setWantsKeyboardFocus (true);

    renameEditor.setVisible (false);
    renameEditor.setMultiLine (false);
    renameEditor.setReturnKeyStartsNewLine (false);
    renameEditor.setInputRestrictions (40);
    renameEditor.setJustification (juce::Justification::centred);
    renameEditor.setIndents (6, 2);
    renameEditor.setFont (juce::Font (juce::FontOptions (14.0f)));
    renameEditor.setColour (juce::TextEditor::backgroundColourId,
                            MixerLookAndFeel::getElevatedColour());
    renameEditor.setColour (juce::TextEditor::textColourId,
                            MixerLookAndFeel::getTextColour());
    renameEditor.setColour (juce::TextEditor::highlightColourId,
                            MixerLookAndFeel::getAccentColour().withAlpha (0.35f));
    renameEditor.setColour (juce::TextEditor::outlineColourId,
                            MixerLookAndFeel::getAccentColour());
    renameEditor.setColour (juce::TextEditor::focusedOutlineColourId,
                            MixerLookAndFeel::getAccentColour());
    renameEditor.onReturnKey = [this] { commitRename (true); };
    renameEditor.onEscapeKey = [this] { commitRename (false); };
    renameEditor.onFocusLost = [this] { commitRename (true); };
    addChildComponent (renameEditor);

    updateDisplay();
}

//==============================================================================
void PluginSlotComponent::resized()
{
    renameEditor.setBounds (getLocalBounds().removeFromTop (24).reduced (1));
}

//==============================================================================
void PluginSlotComponent::showRenameEditor()
{
    if (isBusy() || pluginName.isEmpty() || settingsLocked)
        return;

    renameEditor.setText (pluginName, juce::dontSendNotification);
    renameEditor.setVisible (true);
    renameEditor.toFront (true);
    repaint();
    renameEditor.grabKeyboardFocus();
    renameEditor.selectAll();
}

//==============================================================================
void PluginSlotComponent::commitRename (bool accept)
{
    if (! renameEditor.isVisible())
        return;

    const auto newName = renameEditor.getText().trim();
    renameEditor.setVisible (false);
    repaint();

    if (accept && newName != pluginName)
        listeners.call ([this, &newName] (Listener& l) { l.pluginSlotRenameRequested (slotIndex, newName); });
}

//==============================================================================
void PluginSlotComponent::setPluginInfo (const juce::String& name, bool isBypassed)
{
    pluginName = name;
    bypassed = isBypassed;

    // 空槽位不再保留侧链来源显示
    if (pluginName.isEmpty())
    {
        sidechainSupported = false;
        sidechainSourceLabel.clear();

        if (renameEditor.isVisible())
        {
            renameEditor.setVisible (false);
            repaint();
        }
    }

    updateDisplay();
}

//==============================================================================
void PluginSlotComponent::setSettingsLocked (bool locked)
{
    if (settingsLocked == locked)
        return;

    settingsLocked = locked;
    powerButtonPressed = false;
    repaint();
}

//==============================================================================
void PluginSlotComponent::setSidechainState (bool supported, const juce::String& sourceLabel)
{
    if (sidechainSupported == supported && sidechainSourceLabel == sourceLabel)
        return;

    sidechainSupported = supported;
    sidechainSourceLabel = sourceLabel;
    updateDisplay();
}

//==============================================================================
void PluginSlotComponent::setPluginBusyState (PluginSlotBusyState newState, const juce::String& name)
{
    if (busyState == newState && busyPluginName == name)
        return;

    busyState = newState;
    busyPluginName = newState == PluginSlotBusyState::none ? juce::String() : name;
    powerButtonPressed = false;

    updateDisplay();
}

//==============================================================================
void PluginSlotComponent::updateDisplay()
{
    if (busyState == PluginSlotBusyState::loading)
    {
        displayText = busyPluginName.isNotEmpty()
                          ? TRANS ("正在加载") + " " + busyPluginName + "..."
                          : TRANS ("正在加载") + "...";
    }
    else if (busyState == PluginSlotBusyState::removing)
    {
        displayText = busyPluginName.isNotEmpty()
                          ? TRANS ("正在移除") + " " + busyPluginName + "..."
                          : TRANS ("正在移除") + "...";
    }
    else if (pluginName.isEmpty())
    {
        // 空槽位不显示文字，仅用更暗的底色提示
        displayText.clear();
    }
    else
    {
        displayText = pluginName;

        if (sidechainSourceLabel.isNotEmpty())
            displayText += TRANS ("  侧链:") + sidechainSourceLabel;
    }

    repaint();
}

//==============================================================================
bool PluginSlotComponent::shouldShowPowerButton() const
{
    return ! settingsLocked && ! isBusy() && pluginName.isNotEmpty();
}

juce::Rectangle<int> PluginSlotComponent::getPowerButtonBounds() const
{
    constexpr int width = 7;
    return { 3, 0, width, getHeight() };
}

//==============================================================================
void PluginSlotComponent::drawPowerButton (juce::Graphics& g)
{
    if (! shouldShowPowerButton())
        return;

    const auto iconBounds = getPowerButtonBounds().toFloat();
    auto dotCentre = juce::Point<float> (iconBounds.getCentreX(), 12.0f);
    dotCentre.x += 1.0f;
    dotCentre.y -= 3.0f;
    const auto dotBounds = juce::Rectangle<float> (4.0f, 4.0f).withCentre (dotCentre);
    // 关闭（旁通）时圆点与轨道背景同色；按压时变暗作为反馈
    const auto baseColour = bypassed
                                ? MixerLookAndFeel::getSurfaceColour()
                                : powerButtonPressed
                                      ? MixerLookAndFeel::getMutedTextColour().darker (0.45f)
                                      : MixerLookAndFeel::getAccentColour();
    const auto colour = MixerLookAndFeel::getTrackTintedColour (*this, baseColour);

    g.setColour (colour);
    g.fillEllipse (dotBounds);

    // 分割线始终使用轨道背景色
    const auto separatorX = static_cast<float> (getPowerButtonBounds().getRight() + 3) + 0.5f;
    g.setColour (MixerLookAndFeel::getTrackTintedColour (
        *this, MixerLookAndFeel::getSurfaceColour()));
    g.drawLine (separatorX, 3.0f, separatorX, 21.0f, 1.0f);
}

//==============================================================================
void PluginSlotComponent::paint (juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat().reduced (1.0f);
    auto tint = [this] (juce::Colour colour)
    {
        return MixerLookAndFeel::getTrackTintedColour (*this, colour);
    };

    if (isBusy())
    {
        // 进行中（加载/卸载）：淡蓝底提示
        g.setColour (tint (MixerLookAndFeel::getAccentColour()).withAlpha (0.18f));
        g.fillRoundedRectangle (bounds, 4.0f);
    }
    else if (pluginName.isNotEmpty() && ! bypassed)
    {
        // 插件启用：用更亮的背景提示“已打开”
        g.setColour (tint (MixerLookAndFeel::getBorderColour()));
        g.fillRoundedRectangle (bounds, 4.0f);
    }
    else if (pluginName.isNotEmpty())
    {
        // 旁通：沿用原先启用状态的背景色
        g.setColour (tint (MixerLookAndFeel::getElevatedColour()));
        g.fillRoundedRectangle (bounds, 4.0f);
    }
    else if (pluginName.isEmpty())
    {
        // 空槽位：比轨道背景更暗的色块
        g.setColour (tint (MixerLookAndFeel::getBackgroundColour()));
        g.fillRoundedRectangle (bounds, 4.0f);
    }

    if (dropTargetHighlighted)
    {
        g.setColour (tint (MixerLookAndFeel::getAccentColour()).withAlpha (0.4f));
        g.fillRoundedRectangle (bounds, 4.0f);
    }

    auto textColour = MixerLookAndFeel::getTextColour();

    if (isBusy())
        textColour = MixerLookAndFeel::getAccentColour();
    else if (pluginName.isEmpty() || bypassed)
        textColour = MixerLookAndFeel::getMutedTextColour();

    drawPowerButton (g);

    g.setColour (textColour);
    g.setFont (juce::Font (juce::FontOptions (14.0f)));
    if (! renameEditor.isVisible() && displayText.isNotEmpty())
    {
        auto textBounds = getLocalBounds().removeFromTop (24).reduced (8, 0);

        if (shouldShowPowerButton())
            textBounds.setX (getPowerButtonBounds().getRight() + 5);

        textBounds.removeFromRight (6);

        // 禁用自动省略号，超长的插件名直接由文本区域裁切。
        g.drawText (displayText, textBounds,
                    settingsLocked ? juce::Justification::centred : juce::Justification::centredLeft,
                    false);
    }
}

//==============================================================================
void PluginSlotComponent::mouseDown (const juce::MouseEvent& event)
{
    mouseDownPos = event.getPosition();
    isDragging = false;
    powerButtonPressed = false;

    if (event.mods.isPopupMenu())
    {
        showContextMenu (event.getPosition());
        return;
    }

    if (shouldShowPowerButton() && getPowerButtonBounds().contains (event.getPosition()))
    {
        powerButtonPressed = true;
        repaint();
        return;
    }

    grabKeyboardFocus();
}

//==============================================================================
void PluginSlotComponent::mouseDrag (const juce::MouseEvent& event)
{
    if (isDragging || powerButtonPressed)
        return;

    // 空槽、进行中的槽位、锁定设置或未绑定有效轨道时禁止拖拽
    if (isBusy() || pluginName.isEmpty() || settingsLocked || ownerTrackIndex < 0)
        return;

    if (event.getPosition().getDistanceFrom (mouseDownPos) >= dragThresholdPixels)
    {
        if (auto* dragContainer = juce::DragAndDropContainer::findParentDragContainerFor (this))
        {
            isDragging = true;
            dragContainer->startDragging (juce::var ("slot:" + juce::String (ownerTrackIndex)
                                                     + ":" + juce::String (slotIndex)),
                                          this);
        }
    }
}

//==============================================================================
void PluginSlotComponent::mouseUp (const juce::MouseEvent& event)
{
    const bool wasPowerButtonPressed = powerButtonPressed;
    powerButtonPressed = false;

    if (isDragging || event.mods.isPopupMenu() || isBusy())
        return;

    // 空槽单击不响应：加载插件统一走右键菜单
    if (pluginName.isEmpty())
        return;

    if (! settingsLocked)
    {
        if (wasPowerButtonPressed && getPowerButtonBounds().contains (event.getPosition()))
            toggleBypass();

        repaint();
        return; // 解锁后单击插件名不切换，双击用于打开编辑器
    }

    toggleBypass(); // 锁定状态保持原有操作逻辑
}

//==============================================================================
void PluginSlotComponent::mouseDoubleClick (const juce::MouseEvent& event)
{
    if (settingsLocked || isBusy() || pluginName.isEmpty() || event.mods.isPopupMenu())
        return;

    if (shouldShowPowerButton() && getPowerButtonBounds().contains (event.getPosition()))
        return;

    listeners.call ([this] (Listener& l) { l.pluginSlotClicked (slotIndex); });
}

//==============================================================================
void PluginSlotComponent::showContextMenu (juce::Point<int> clickPos)
{
    juce::PopupMenu menu;

    if (busyState == PluginSlotBusyState::loading)
    {
        // 加载中：只提供取消，避免重复加载
        menu.addItem (12, TRANS ("取消加载"), true, false);
    }
    else if (busyState == PluginSlotBusyState::removing)
    {
        // 卸载中：不可取消，仅提示当前状态，避免误操作
        menu.addItem (13, TRANS ("正在移除插件..."), false, false);
    }
    else if (settingsLocked)
    {
        // 锁定期间只保留旁通开关
        if (pluginName.isNotEmpty())
            menu.addItem (3, TRANS (bypassed ? "取消旁通" : "旁通"), true, bypassed);
        else
            menu.addItem (14, TRANS ("已锁定"), false, false);
    }
    else if (pluginName.isNotEmpty())
    {
        menu.addItem (1, TRANS ("打开插件编辑器"), true, false);
        menu.addItem (2, TRANS ("替换插件..."), true, false);
        menu.addItem (15, TRANS ("重命名..."), true, false);
        menu.addItem (3, TRANS (bypassed ? "取消旁通" : "旁通"), true, bypassed);

        if (sidechainSupported)
        {
            menu.addSeparator();
            menu.addItem (9, TRANS ("侧链来源..."), true, false);
        }

        menu.addSeparator();
        menu.addItem (4, TRANS ("复制插件"), true, false);
        menu.addItem (5, TRANS ("粘贴插件"), true, false);
        menu.addSeparator();
        menu.addItem (6, TRANS ("删除"), true, false);
    }
    else
    {
        menu.addItem (10, TRANS ("加载插件..."), true, false);
        menu.addItem (11, TRANS ("粘贴插件"), true, false);
    }

    auto screenPos = localPointToGlobal (clickPos);
    auto targetArea = juce::Rectangle<int> (screenPos.x, screenPos.y, 1, 1);

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetScreenArea (targetArea)
                                                              .withMinimumWidth (160),
                        [this] (int result)
    {
        switch (result)
        {
            case 1:
                listeners.call ([this] (Listener& l) { l.pluginSlotClicked (slotIndex); });
                break;
            case 2:
                listeners.call ([this] (Listener& l) { l.pluginSlotReplaceRequested (slotIndex); });
                break;
            case 3:
                toggleBypass();
                break;
            case 4:
                listeners.call ([this] (Listener& l) { l.pluginSlotCopyRequested (slotIndex); });
                break;
            case 5:
            case 11:
                listeners.call ([this] (Listener& l) { l.pluginSlotPasteRequested (slotIndex); });
                break;
            case 6:
                listeners.call ([this] (Listener& l) { l.pluginSlotDeleteRequested (slotIndex); });
                break;
            case 9:
                listeners.call ([this] (Listener& l) { l.pluginSlotSidechainRequested (slotIndex); });
                break;
            case 10:
                listeners.call ([this] (Listener& l) { l.pluginSlotClicked (slotIndex); });
                break;
            case 12:
                listeners.call ([this] (Listener& l) { l.pluginSlotLoadCancelRequested (slotIndex); });
                break;
            case 15:
                showRenameEditor();
                break;
            default:
                break;
        }
    });
}

//==============================================================================
void PluginSlotComponent::setBypassed (bool shouldBypass)
{
    // 进行中（加载/卸载）不接受旁通变更，避免与最终状态冲突
    if (isBusy() || pluginName.isEmpty() || bypassed == shouldBypass)
        return;

    bypassed = shouldBypass;

    listeners.call ([this] (Listener& l) { l.pluginSlotBypassToggled (slotIndex, bypassed); });
    repaint();
}

//==============================================================================
void PluginSlotComponent::setDropTargetHighlighted (bool shouldHighlight)
{
    if (dropTargetHighlighted == shouldHighlight)
        return;

    dropTargetHighlighted = shouldHighlight;
    repaint();
}

//==============================================================================
void PluginSlotComponent::toggleBypass()
{
    if (pluginName.isEmpty())
        return;

    setBypassed (! bypassed);
}

} // namespace minimixer
