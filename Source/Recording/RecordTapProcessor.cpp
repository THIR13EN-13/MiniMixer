#include "RecordTapProcessor.h"

namespace minimixer
{

RecordTapProcessor::RecordTapProcessor()
    : juce::AudioProcessor (BusesProperties()
                                .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                                .withOutput ("Output", juce::AudioChannelSet::stereo(), true))
{
}

//==============================================================================
void RecordTapProcessor::prepareToPlay (double, int) {}

bool RecordTapProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
        && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void RecordTapProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    if (auto* activeWriter = writer.load (std::memory_order_acquire))
    {
        activeWriter->write (buffer.getArrayOfReadPointers(), buffer.getNumSamples());
        capturePeaks (buffer);
    }

    // 透传：buffer 已是输入信号，无需额外拷贝
}

//==============================================================================
void RecordTapProcessor::capturePeaks (const juce::AudioBuffer<float>& buffer) noexcept
{
    const int numSamples = buffer.getNumSamples();

    if (numSamples <= 0 || buffer.getNumChannels() <= 0)
        return;

    const float* left = buffer.getReadPointer (0);
    const float* right = buffer.getNumChannels() > 1 ? buffer.getReadPointer (1) : nullptr;

    for (int i = 0; i < numSamples; ++i)
    {
        const float value = right != nullptr ? 0.5f * (left[i] + right[i]) : left[i];

        peakMin = juce::jmin (peakMin, value);
        peakMax = juce::jmax (peakMax, value);

        if (++peakSamples >= peakBucketSize)
        {
            pushPeak (peakMin, peakMax);
            peakMin = 0.0f;
            peakMax = 0.0f;
            peakSamples = 0;
        }
    }
}

void RecordTapProcessor::pushPeak (float minValue, float maxValue) noexcept
{
    int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
    peakFifo.prepareToWrite (1, start1, size1, start2, size2);

    if (size1 > 0)
        peakStorage[static_cast<size_t> (start1)] = { minValue, maxValue };
    else if (size2 > 0)
        peakStorage[static_cast<size_t> (start2)] = { minValue, maxValue };
    else
        return; // 队列已满：丢弃，界面上少几列不影响使用

    peakFifo.finishedWrite (size1 + size2);
}

void RecordTapProcessor::resetPeakAccumulator() noexcept
{
    peakFifo.reset();
    peakMin = 0.0f;
    peakMax = 0.0f;
    peakSamples = 0;
}

int RecordTapProcessor::readPeaks (Peak* dest, int maxCount) noexcept
{
    if (dest == nullptr || maxCount <= 0)
        return 0;

    int start1 = 0, num1 = 0, start2 = 0, num2 = 0;
    peakFifo.prepareToRead (maxCount, start1, num1, start2, num2);

    int total = 0;

    for (int i = 0; i < num1; ++i)
        dest[total++] = peakStorage[static_cast<size_t> (start1 + i)];

    for (int i = 0; i < num2; ++i)
        dest[total++] = peakStorage[static_cast<size_t> (start2 + i)];

    peakFifo.finishedRead (total);
    return total;
}

//==============================================================================
void RecordTapProcessor::setWriter (juce::AudioFormatWriter::ThreadedWriter* newWriter) noexcept
{
    writer.store (newWriter, std::memory_order_release);
}

void RecordTapProcessor::clearWriter() noexcept
{
    writer.store (nullptr, std::memory_order_release);
}

} // namespace minimixer
