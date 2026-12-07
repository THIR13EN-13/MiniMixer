#include "RecordingWaveformComponent.h"
#include "../LookAndFeel/MixerLookAndFeel.h"

namespace minimixer
{

//==============================================================================
std::shared_ptr<RecordingWaveformData> RecordingWaveformData::load (const juce::File& file)
{
    if (! file.existsAsFile())
        return nullptr;

    juce::WavAudioFormat wavFormat;

    auto stream = file.createInputStream();

    if (stream == nullptr)
        return nullptr;

    std::unique_ptr<juce::AudioFormatReader> reader (wavFormat.createReaderFor (stream.release(), true));

    if (reader == nullptr || reader->lengthInSamples <= 0)
        return nullptr;

    auto result = std::make_shared<RecordingWaveformData>();
    result->sampleRate = juce::jmax (1.0, reader->sampleRate);
    result->lengthSeconds = static_cast<double> (reader->lengthInSamples) / result->sampleRate;

    constexpr int bucket = 32;
    result->bucketSize = bucket;

    const auto totalSamples = reader->lengthInSamples;
    const auto bucketCount = static_cast<size_t> ((totalSamples + bucket - 1) / bucket);
    result->peaks.reserve (bucketCount);

    constexpr int blockSize = 16384;
    const bool sourceIsStereo = reader->numChannels >= 2;
    juce::AudioBuffer<float> buffer (sourceIsStereo ? 2 : 1, blockSize);

    juce::int64 position = 0;
    float currentMin = 0.0f;
    float currentMax = 0.0f;
    int countInBucket = 0;

    while (position < totalSamples)
    {
        const auto numSamples = static_cast<int> (juce::jmin<juce::int64> (blockSize, totalSamples - position));

        buffer.clear();
        reader->read (&buffer, 0, numSamples, position, true, sourceIsStereo);

        const bool stereo = buffer.getNumChannels() >= 2;

        for (int i = 0; i < numSamples; ++i)
        {
            const float value = stereo ? 0.5f * (buffer.getSample (0, i) + buffer.getSample (1, i))
                                       : buffer.getSample (0, i);

            currentMin = juce::jmin (currentMin, value);
            currentMax = juce::jmax (currentMax, value);

            if (++countInBucket >= bucket)
            {
                result->peaks.push_back ({ currentMin, currentMax });
                currentMin = 0.0f;
                currentMax = 0.0f;
                countInBucket = 0;
            }
        }

        position += numSamples;
    }

    if (countInBucket > 0)
        result->peaks.push_back ({ currentMin, currentMax });

    return result;
}

//==============================================================================
RecordingWaveformComponent::RecordingWaveformComponent()
{
    setInterceptsMouseClicks (true, false);
}

void RecordingWaveformComponent::setData (std::shared_ptr<RecordingWaveformData> newData)
{
    data = std::move (newData);
    repaint();
}

void RecordingWaveformComponent::clearData()
{
    data.reset();
    repaint();
}

void RecordingWaveformComponent::setViewRange (double startSeconds, double lengthSeconds)
{
    viewStart = startSeconds;
    viewLength = juce::jmax (0.01, lengthSeconds);
    repaint();
}

void RecordingWaveformComponent::setPlayhead (double seconds)
{
    if (std::abs (seconds - playheadSeconds) < 0.0005)
        return;

    playheadSeconds = seconds;
    repaint();
}

void RecordingWaveformComponent::setShowTimeRuler (bool shouldShow)
{
    showTimeRuler = shouldShow;
    repaint();
}

void RecordingWaveformComponent::setLoopRange (double startSeconds, double endSeconds)
{
    loopStartSeconds = startSeconds;
    loopEndSeconds = endSeconds;
    repaint();
}

void RecordingWaveformComponent::clearLoopRange()
{
    loopStartSeconds = -1.0;
    loopEndSeconds = -1.0;
    repaint();
}

//==============================================================================
juce::Rectangle<float> RecordingWaveformComponent::getRulerArea() const
{
    return getLocalBounds().toFloat().reduced (1.0f).removeFromTop (16.0f);
}

juce::Rectangle<float> RecordingWaveformComponent::getWaveArea() const
{
    auto bounds = getLocalBounds().toFloat().reduced (1.0f);
    bounds.removeFromTop (16.0f);
    return bounds;
}

double RecordingWaveformComponent::timeAtX (float x) const
{
    const auto area = getWaveArea();

    if (area.getWidth() <= 1.0f || viewLength <= 0.0)
        return viewStart;

    const auto proportion = juce::jlimit (0.0, 1.0, static_cast<double> ((x - area.getX()) / area.getWidth()));
    return viewStart + proportion * viewLength;
}

float RecordingWaveformComponent::xAtTime (double seconds) const
{
    const auto area = getWaveArea();

    if (viewLength <= 0.0)
        return area.getX();

    return area.getX() + static_cast<float> ((seconds - viewStart) / viewLength) * area.getWidth();
}

//==============================================================================
void RecordingWaveformComponent::paint (juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();

    g.setColour (MixerLookAndFeel::getBackgroundColour());
    g.fillRoundedRectangle (bounds, 4.0f);

    auto rulerBand = bounds.removeFromTop (16.0f);
    auto ruler = rulerBand.reduced (4.0f, 0.0f);

    if (showTimeRuler)
    {
        g.setFont (juce::Font (juce::FontOptions (10.0f)));
        g.setColour (MixerLookAndFeel::getMutedTextColour());

        // 选择合适的时间刻度间隔
        const double targetTicks = juce::jmax (2.0, ruler.getWidth() / 90.0);
        double step = viewLength / targetTicks;
        static const double candidates[] { 0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0,
                                          15.0, 30.0, 60.0, 120.0, 300.0, 600.0 };

        for (double candidate : candidates)
            if (candidate >= step)
            {
                step = candidate;
                break;
            }

        const double firstTick = std::ceil (viewStart / step) * step;

        for (double t = firstTick; t <= viewStart + viewLength; t += step)
        {
            const auto x = xAtTime (t);

            if (x < ruler.getX() - 1.0f || x > ruler.getRight() + 1.0f)
                continue;

            g.setColour (MixerLookAndFeel::getBorderColour().withAlpha (0.8f));
            g.drawVerticalLine (juce::roundToInt (x), ruler.getBottom() - 3.0f, ruler.getBottom());

            const int total = juce::jmax (0, static_cast<int> (t));
            const auto text = step >= 1.0
                                  ? juce::String::formatted ("%d:%02d", total / 60, total % 60)
                                  : juce::String::formatted ("%.2fs", t);

            g.setColour (MixerLookAndFeel::getMutedTextColour());
            g.drawText (text, juce::Rectangle<float> (x + 3.0f, 0.0f, 56.0f, ruler.getHeight()),
                        juce::Justification::centredLeft, false);
        }
    }

    // 所有录音轨都保留时间线区域（用于框选循环范围）
    g.setColour (MixerLookAndFeel::getBorderColour().withAlpha (0.35f));
    g.drawHorizontalLine (juce::roundToInt (rulerBand.getBottom() - 1.0f),
                          rulerBand.getX(), rulerBand.getRight());

    const auto area = getWaveArea();

    g.setColour (MixerLookAndFeel::getBorderColour().withAlpha (0.5f));
    g.drawHorizontalLine (juce::roundToInt (area.getCentreY()), area.getX(), area.getRight());

    if (data == nullptr || data->peaks.empty())
    {
        g.setColour (MixerLookAndFeel::getMutedTextColour());
        g.setFont (juce::Font (juce::FontOptions (12.0f)));
        g.drawText (TRANS ("尚未录音"), area, juce::Justification::centred, false);
        return;
    }

    const int columns = juce::jmax (1, static_cast<int> (area.getWidth()));
    const double samplesPerBucket = data->bucketSize;
    const double secondsPerBucket = samplesPerBucket / data->sampleRate;

    g.setColour (MixerLookAndFeel::getMeterGreen());

    const float centreY = area.getCentreY();
    const float halfHeight = area.getHeight() * 0.46f;

    for (int col = 0; col < columns; ++col)
    {
        const double t0 = viewStart + viewLength * (static_cast<double> (col) / columns);
        const double t1 = viewStart + viewLength * (static_cast<double> (col + 1) / columns);

        const auto bucketStart = static_cast<int64_t> (t0 / secondsPerBucket);
        const auto bucketEnd = juce::jmax<juce::int64> (bucketStart + 1,
                                                        static_cast<int64_t> (std::ceil (t1 / secondsPerBucket)));

        if (bucketStart >= static_cast<int64_t> (data->peaks.size()))
            break;

        float minValue = 0.0f;
        float maxValue = 0.0f;

        for (auto b = bucketStart; b < bucketEnd && b < static_cast<int64_t> (data->peaks.size()); ++b)
        {
            minValue = juce::jmin (minValue, data->peaks[static_cast<size_t> (b)].minValue);
            maxValue = juce::jmax (maxValue, data->peaks[static_cast<size_t> (b)].maxValue);
        }

        const float top = centreY - juce::jlimit (-1.0f, 1.0f, maxValue) * halfHeight;
        const float bottom = centreY - juce::jlimit (-1.0f, 1.0f, minValue) * halfHeight;

        g.drawVerticalLine (juce::roundToInt (area.getX()) + col, top, juce::jmax (top + 1.0f, bottom));
    }

    // 循环范围框选
    auto drawSelection = [this, &g, &area] (double startSeconds, double endSeconds)
    {
        if (endSeconds <= startSeconds)
            return;

        const auto x1 = juce::jlimit (area.getX(), area.getRight(), xAtTime (startSeconds));
        const auto x2 = juce::jlimit (area.getX(), area.getRight(), xAtTime (endSeconds));

        if (x2 - x1 < 1.0f)
            return;

        g.setColour (MixerLookAndFeel::getMeterGreen().withAlpha (0.16f));
        g.fillRect (juce::Rectangle<float> (x1, area.getY(), x2 - x1, area.getHeight()));

        g.setColour (MixerLookAndFeel::getMeterGreen().withAlpha (0.9f));
        g.drawVerticalLine (juce::roundToInt (x1), area.getY(), area.getBottom());
        g.drawVerticalLine (juce::roundToInt (x2), area.getY(), area.getBottom());

        // 时间线区域内的边界拖动手柄
        const auto ruler = getRulerArea();
        g.fillRect (juce::Rectangle<float> (x1 - 3.0f, ruler.getBottom() - 7.0f, 6.0f, 7.0f));
        g.fillRect (juce::Rectangle<float> (x2 - 3.0f, ruler.getBottom() - 7.0f, 6.0f, 7.0f));
    };

    if (dragMode != DragMode::none && dragMode != DragMode::pan && dragMoved)
        drawSelection (juce::jmin (dragSelectionStart, dragSelectionEnd),
                       juce::jmax (dragSelectionStart, dragSelectionEnd));
    else
        drawSelection (loopStartSeconds, loopEndSeconds);

    // 播放头
    if (playheadSeconds >= viewStart && playheadSeconds <= viewStart + viewLength)
    {
        const auto x = xAtTime (playheadSeconds);

        g.setColour (MixerLookAndFeel::getTextColour());
        g.drawVerticalLine (juce::roundToInt (x), area.getY(), area.getBottom());

        juce::Path marker;
        marker.addTriangle (x - 4.0f, area.getY(), x + 4.0f, area.getY(), x, area.getY() + 6.0f);
        g.fillPath (marker);
    }
}

//==============================================================================
void RecordingWaveformComponent::mouseDown (const juce::MouseEvent& e)
{
    const auto ruler = getRulerArea();
    const auto wave = getWaveArea();

    dragMoved = false;
    dragMode = DragMode::none;
    dragStartX = e.position.x;

    // 上方时间线：框选循环范围 / 拖动已有边界
    if (ruler.contains (e.position))
    {
        dragSelectionStart = loopStartSeconds;
        dragSelectionEnd = loopEndSeconds;

        if (loopEndSeconds > loopStartSeconds)
        {
            const auto startX = xAtTime (loopStartSeconds);
            const auto endX = xAtTime (loopEndSeconds);

            if (std::abs (e.position.x - startX) <= 5.0f)
            {
                dragMode = DragMode::selectStart;
                return;
            }

            if (std::abs (e.position.x - endX) <= 5.0f)
            {
                dragMode = DragMode::selectEnd;
                return;
            }
        }

        dragMode = DragMode::selectNew;
        dragAnchorSeconds = timeAtX (e.position.x);
        dragSelectionStart = dragAnchorSeconds;
        dragSelectionEnd = dragAnchorSeconds;
        return;
    }

    // 波形区域：拖动平移预览
    if (wave.contains (e.position))
        dragMode = DragMode::pan;
}

void RecordingWaveformComponent::mouseDrag (const juce::MouseEvent& e)
{
    if (dragMode == DragMode::pan)
    {
        const auto area = getWaveArea();
        const auto deltaPixels = e.position.x - dragStartX;

        if (! dragMoved && std::abs (deltaPixels) < 3.0f)
            return;

        dragMoved = true;
        dragStartX = e.position.x;

        if (area.getWidth() > 1.0f && onPan != nullptr)
            onPan (-static_cast<double> (deltaPixels) / area.getWidth() * viewLength);

        return;
    }

    if (dragMode == DragMode::none || data == nullptr)
        return;

    dragMoved = true;

    const double time = timeAtX (e.position.x);
    const double maxLength = juce::jmax (0.0, data->lengthSeconds);

    switch (dragMode)
    {
        case DragMode::selectNew:
            dragSelectionStart = juce::jlimit (0.0, maxLength, juce::jmin (dragAnchorSeconds, time));
            dragSelectionEnd = juce::jlimit (0.0, maxLength, juce::jmax (dragAnchorSeconds, time));
            break;

        case DragMode::selectStart:
            dragSelectionStart = juce::jlimit (0.0, juce::jmax (0.0, dragSelectionEnd - 0.02),
                                               juce::jlimit (0.0, maxLength, time));
            break;

        case DragMode::selectEnd:
            dragSelectionEnd = juce::jlimit (juce::jmin (maxLength, dragSelectionStart + 0.02),
                                             maxLength, juce::jlimit (0.0, maxLength, time));
            break;

        case DragMode::pan:
        case DragMode::none:
            break;
    }

    repaint();
}

void RecordingWaveformComponent::mouseUp (const juce::MouseEvent& e)
{
    const auto mode = dragMode;
    dragMode = DragMode::none;

    if (mode == DragMode::pan)
    {
        if (! dragMoved && data != nullptr && onSeek != nullptr)
            onSeek (timeAtX (e.position.x));

        repaint();
        return;
    }

    if (mode == DragMode::selectNew || mode == DragMode::selectStart || mode == DragMode::selectEnd)
        commitSelection();
}

void RecordingWaveformComponent::commitSelection()
{
    const bool moved = dragMoved;
    dragMoved = false;

    if (! moved || data == nullptr)
    {
        repaint();
        return;
    }

    const double start = juce::jmin (dragSelectionStart, dragSelectionEnd);
    const double end = juce::jmax (dragSelectionStart, dragSelectionEnd);

    if (end - start < 0.02)
    {
        repaint();
        return;
    }

    loopStartSeconds = start;
    loopEndSeconds = end;

    if (onSelectionChanged != nullptr)
        onSelectionChanged (start, end);

    repaint();
}

void RecordingWaveformComponent::mouseDoubleClick (const juce::MouseEvent& e)
{
    // 只有双击上方时间线才取消框选
    if (! getRulerArea().contains (e.position))
        return;

    if (loopEndSeconds <= loopStartSeconds)
        return;

    clearLoopRange();

    if (onSelectionCleared != nullptr)
        onSelectionCleared();
}

void RecordingWaveformComponent::mouseWheelMove (const juce::MouseEvent& e,
                                                 const juce::MouseWheelDetails& wheel)
{
    if (data == nullptr || onZoom == nullptr)
        return;

    const auto factor = wheel.deltaY > 0.0f ? 1.25 : (wheel.deltaY < 0.0f ? 0.8 : 1.0);

    if (factor != 1.0)
        onZoom (factor, timeAtX (e.position.x));
}

} // namespace minimixer
