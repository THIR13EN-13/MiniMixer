#pragma once

#include <JuceHeader.h>

namespace minimixer
{

/** 统一的相对精度拖动：垂直推子、横向音量条和双轴旋钮共用同一套算法。 */
class PrecisionDragSlider  : public juce::Slider
{
public:
    enum class DragMode
    {
        horizontal,
        vertical,
        horizontalAndVertical
    };

    void setPrecisionDragMode (DragMode newMode, double newBaseSensitivity = 1.0) noexcept;

protected:
    explicit PrecisionDragSlider (DragMode mode = DragMode::horizontalAndVertical,
                                  double baseSensitivity = 1.0) noexcept;

    void mouseDown (const juce::MouseEvent& event) override final;
    void mouseDrag (const juce::MouseEvent& event) override final;
    void mouseUp (const juce::MouseEvent& event) override final;

    virtual bool canBeginDrag (const juce::MouseEvent& event) const;
    virtual double getDragPixelsForFullRange();
    virtual void dragEnded (const juce::MouseEvent& event);

private:
    DragMode dragMode;
    double baseSensitivity = 1.0;
    double dragStartValue = 0.0;
    double controlSensitivity = 1.0;
    double accumulatedDistance = 0.0;
    double smoothedSpeed = 1.0;
    int lastDragX = 0;
    int lastDragY = 0;
    juce::int64 lastDragTimeMs = 0;
    bool dragging = false;
};

} // namespace minimixer
