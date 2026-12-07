#include "SlideToConfirmComponent.h"
#include "../LookAndFeel/MixerLookAndFeel.h"

namespace minimixer
{

//==============================================================================
SlideToConfirmComponent::SlideToConfirmComponent (const juce::String& titleText,
                                                  const juce::String& hintText)
    : title (titleText), hint (hintText)
{
}

//==============================================================================
juce::Rectangle<float> SlideToConfirmComponent::getTrackBounds() const
{
    const auto area = getLocalBounds().toFloat();
    const auto trackHeight = 40.0f;
    return { area.getX() + 24.0f, area.getY() + 82.0f,
             juce::jmax (1.0f, area.getWidth() - 48.0f), trackHeight };
}

//==============================================================================
juce::Rectangle<float> SlideToConfirmComponent::getHandleBounds() const
{
    auto track = getTrackBounds();
    const auto handleSize = track.getHeight();
    const auto travel = juce::jmax (0.0f, track.getWidth() - handleSize);

    return { track.getX() + travel * value, track.getY(), handleSize, handleSize };
}

//==============================================================================
void SlideToConfirmComponent::paint (juce::Graphics& g)
{
    const auto area = getLocalBounds().reduced (24, 0);

    g.setColour (MixerLookAndFeel::getTextColour());
    g.setFont (juce::Font (juce::FontOptions (15.0f)).boldened());
    g.drawText (title, area.withY (area.getY() + 18).withHeight (26),
                juce::Justification::centredLeft, true);

    g.setColour (MixerLookAndFeel::getMutedTextColour());
    g.setFont (juce::Font (juce::FontOptions (12.0f)));
    g.drawText (hint, area.withY (area.getY() + 46).withHeight (20),
                juce::Justification::centredLeft, true);

    auto track = getTrackBounds();

    g.setColour (MixerLookAndFeel::getSurfaceColour());
    g.fillRoundedRectangle (track, track.getHeight() * 0.5f);

    auto filled = track.withWidth (juce::jmax (track.getHeight(), track.getWidth() * value));

    g.setColour (MixerLookAndFeel::getBorderColour());
    g.fillRoundedRectangle (filled, track.getHeight() * 0.5f);

    auto handle = getHandleBounds();

    g.setColour (MixerLookAndFeel::getElevatedColour());
    g.fillEllipse (handle.reduced (2.0f));

    g.setColour (MixerLookAndFeel::getAccentColour());
    g.drawEllipse (handle.reduced (2.0f), 1.5f);
}

//==============================================================================
void SlideToConfirmComponent::mouseDown (const juce::MouseEvent& event)
{
    if (completed)
        return;

    if (getHandleBounds().contains (event.position))
        dragging = true;
}

//==============================================================================
void SlideToConfirmComponent::mouseDrag (const juce::MouseEvent& event)
{
    if (! dragging)
        return;

    updateFromMouseX (event.position.x);
    finishIfComplete();
}

//==============================================================================
void SlideToConfirmComponent::mouseUp (const juce::MouseEvent& /*event*/)
{
    if (! dragging)
        return;

    dragging = false;

    if (! completed)
    {
        value = 0.0f;
        repaint();
    }
}

//==============================================================================
void SlideToConfirmComponent::updateFromMouseX (float mouseX)
{
    auto track = getTrackBounds();
    const auto handleSize = track.getHeight();
    const auto travel = juce::jmax (1.0f, track.getWidth() - handleSize);

    value = juce::jlimit (0.0f, 1.0f,
                          (mouseX - track.getX() - handleSize * 0.5f) / travel);
    repaint();
}

//==============================================================================
void SlideToConfirmComponent::finishIfComplete()
{
    if (completed || value < 0.999f)
        return;

    completed = true;
    value = 1.0f;
    repaint();

    juce::Component::SafePointer<SlideToConfirmComponent> safeThis (this);

    juce::MessageManager::callAsync ([safeThis]
    {
        if (safeThis != nullptr && safeThis->onConfirmed != nullptr)
            safeThis->onConfirmed();
    });
}

} // namespace minimixer
