#pragma once

#include <JuceHeader.h>

namespace minimixer
{

/** 为高度很小的 Viewport 绘制的垂直滚动条。

    JUCE 原生 ScrollBar 会在轨道过短时取消滑块绘制；此组件只接管显示和拖动，
    滚动范围仍由 Viewport 内置的 ScrollBar 维护。
*/
class CompactScrollBar  : public juce::Component,
                          private juce::ScrollBar::Listener
{
public:
    explicit CompactScrollBar (juce::ScrollBar& sourceToFollow)
        : source (sourceToFollow)
    {
        source.addListener (this);
        setMouseCursor (juce::MouseCursor::NormalCursor);
    }

    ~CompactScrollBar() override
    {
        source.removeListener (this);
    }

    void paint (juce::Graphics& g) override
    {
        const auto thumb = getThumbBounds();

        if (thumb.isEmpty())
            return;

        auto colour = findColour (juce::ScrollBar::thumbColourId);

        if (isMouseOver() || dragging)
            colour = colour.brighter (0.25f);

        g.setColour (colour);
        g.fillRoundedRectangle (thumb, 2.0f);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu())
            return;

        const auto thumb = getThumbBounds();
        dragging = thumb.contains (e.position);

        if (dragging)
        {
            dragStartY = e.y;
            dragStartRange = source.getCurrentRangeStart();
        }
        else if (! thumb.isEmpty())
        {
            source.moveScrollbarInPages (e.position.y < thumb.getY() ? -1 : 1);
        }
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (! dragging)
            return;

        const auto thumbHeight = getThumbBounds().getHeight();
        const auto travel = juce::jmax (1.0f, static_cast<float> (getHeight()) - thumbHeight);
        const auto total = source.getRangeLimit().getLength();
        const auto scrollRange = juce::jmax (0.0, total - source.getCurrentRangeSize());
        const auto delta = static_cast<double> (e.y - dragStartY) * scrollRange / travel;

        source.setCurrentRangeStart (dragStartRange + delta);
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        dragging = false;
        repaint();
    }

    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& wheel) override
    {
        if (wheel.deltaY != 0.0f)
        {
            source.setCurrentRangeStart (source.getCurrentRangeStart()
                                         - wheel.deltaY * source.getSingleStepSize() * 10.0f);
        }
    }

private:
    juce::Rectangle<float> getThumbBounds() const
    {
        const auto total = source.getRangeLimit().getLength();
        const auto visible = source.getCurrentRangeSize();

        if (total <= visible || visible <= 0.0 || getHeight() <= 0)
            return {};

        const auto trackHeight = static_cast<float> (getHeight());
        const auto thumbHeight = juce::jmin (trackHeight,
                                             juce::jmax (4.0f, trackHeight * static_cast<float> (visible / total)));
        const auto scrollRange = total - visible;
        const auto proportion = scrollRange > 0.0
                                    ? (source.getCurrentRangeStart() - source.getMinimumRangeLimit()) / scrollRange
                                    : 0.0;
        const auto thumbY = static_cast<float> (juce::jlimit (0.0, 1.0, proportion))
                            * (trackHeight - thumbHeight);

        return { 1.0f, thumbY, juce::jmax (1.0f, static_cast<float> (getWidth()) - 2.0f), thumbHeight };
    }

    void scrollBarMoved (juce::ScrollBar*, double) override
    {
        repaint();
    }

    juce::ScrollBar& source;
    bool dragging = false;
    int dragStartY = 0;
    double dragStartRange = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CompactScrollBar)
};

} // namespace minimixer
