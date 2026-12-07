#include "PrecisionDragSlider.h"
#include "../LookAndFeel/MixerLookAndFeel.h"
#include "../Settings/AppSettings.h"

namespace minimixer
{

PrecisionDragSlider::PrecisionDragSlider (DragMode mode, double sensitivity) noexcept
    : dragMode (mode), baseSensitivity (sensitivity)
{
}

void PrecisionDragSlider::setPrecisionDragMode (DragMode newMode, double newBaseSensitivity) noexcept
{
    dragMode = newMode;
    baseSensitivity = newBaseSensitivity;
}

bool PrecisionDragSlider::canBeginDrag (const juce::MouseEvent&) const
{
    return true;
}

double PrecisionDragSlider::getDragPixelsForFullRange()
{
    if (dragMode == DragMode::vertical)
    {
        const auto indent = static_cast<float> (getLookAndFeel().getSliderThumbRadius (*this));
        const auto areaHeight = juce::jmax (1.0f, static_cast<float> (getHeight()) - 2.0f * indent - 4.0f);
        return juce::jmax (1.0f, areaHeight - static_cast<float> (MixerLookAndFeel::faderThumbHeight));
    }

    return 600.0;
}

void PrecisionDragSlider::dragEnded (const juce::MouseEvent&)
{
}

void PrecisionDragSlider::mouseDown (const juce::MouseEvent& event)
{
    if (event.mods.isPopupMenu())
        return;

    // 双击复位优先于拖动命中检查，避免边界回位后第二次点击被误判为未点中滑块。
    if (event.getNumberOfClicks() > 1)
    {
        setValue (getDoubleClickReturnValue(), juce::sendNotificationSync);
        return;
    }

    if (! canBeginDrag (event))
        return;

    dragging = true;
    dragStartValue = getValue();

    controlSensitivity = AppSettings::getInstance().getControlDragSensitivity();

    accumulatedDistance = 0.0;
    smoothedSpeed = 1.0;
    lastDragX = 0;
    lastDragY = 0;
    lastDragTimeMs = 0;
    event.source.enableUnboundedMouseMovement (true, false);
}

void PrecisionDragSlider::mouseDrag (const juce::MouseEvent& event)
{
    if (! dragging || event.mods.isRightButtonDown())
        return;

    const auto range = getMaximum() - getMinimum();

    if (range <= 0.0)
        return;

    const auto currentX = event.getDistanceFromDragStartX();
    const auto currentY = event.getDistanceFromDragStartY();
    const auto movementX = currentX - lastDragX;
    const auto movementY = currentY - lastDragY;
    lastDragX = currentX;
    lastDragY = currentY;

    auto movement = 0.0;

    if (dragMode == DragMode::horizontal)
        movement = movementX;
    else if (dragMode == DragMode::vertical)
        movement = -movementY;
    else
    {
        // 沿指针所在半圈的切线方向旋转：左侧向下减小，右侧向下增大。
        const auto pointerOnLeft = valueToProportionOfLength (getValue()) < 0.5;
        movement = movementX + (pointerOnLeft ? -movementY : movementY);
    }

    const auto nowMs = event.eventTime.toMilliseconds();
    const auto elapsedMs = lastDragTimeMs == 0
                               ? 16.0
                               : juce::jlimit (1.0, 100.0, static_cast<double> (nowMs - lastDragTimeMs));
    lastDragTimeMs = nowMs;

    const auto instantaneousSpeed = std::hypot (static_cast<double> (movementX),
                                                static_cast<double> (movementY)) / elapsedMs;
    const auto smoothing = juce::jlimit (0.08, 1.0, elapsedMs / 50.0);
    smoothedSpeed += (instantaneousSpeed - smoothedSpeed) * smoothing;

    // 速度到调整倍率使用线性映射，慢速更精细、快速更迅速；上下限避免失控。
    const auto velocityGain = juce::jlimit (0.25, 2.5, 0.35 + 0.65 * smoothedSpeed);
    const auto fineAdjustment = (event.mods.isShiftDown() || event.mods.isAltDown()) ? 0.15 : 1.0;
    accumulatedDistance += movement * velocityGain * fineAdjustment;

    const auto sensitivity = baseSensitivity * controlSensitivity;
    const auto delta = accumulatedDistance / getDragPixelsForFullRange() * range * sensitivity;

    setValue (juce::jlimit (getMinimum(), getMaximum(), dragStartValue + delta),
              juce::sendNotificationSync);
}

void PrecisionDragSlider::mouseUp (const juce::MouseEvent& event)
{
    if (! dragging)
        return;

    dragging = false;
    event.source.enableUnboundedMouseMovement (false);
    dragEnded (event);
}

} // namespace minimixer
