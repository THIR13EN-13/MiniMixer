#include "PlaybackProcessor.h"

namespace minimixer
{

PlaybackProcessor::PlaybackProcessor()
    : juce::AudioProcessor (BusesProperties()
                                .withOutput ("Output", juce::AudioChannelSet::stereo(), true))
{
}

PlaybackProcessor::~PlaybackProcessor()
{
    playing.store (false);
    reader.reset();
}

//==============================================================================
void PlaybackProcessor::prepareToPlay (double /*sampleRate*/, int /*maximumExpectedSamplesPerBlock*/)
{
}

void PlaybackProcessor::releaseResources()
{
    playing.store (false);
}

bool PlaybackProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return layouts.getMainInputChannelSet().isDisabled()
        && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

juce::int64 PlaybackProcessor::getEffectiveLoopStart() const
{
    if (reader == nullptr)
        return 0;

    const auto total = reader->lengthInSamples;
    return juce::jlimit<juce::int64> (0, total, loopStart.load (std::memory_order_relaxed));
}

juce::int64 PlaybackProcessor::getEffectiveLoopEnd() const
{
    if (reader == nullptr)
        return 0;

    const auto total = reader->lengthInSamples;
    const auto end = loopEnd.load (std::memory_order_relaxed);

    if (end <= 0)
        return total;

    return juce::jlimit<juce::int64> (0, total, end);
}

void PlaybackProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    buffer.clear();

    if (reader == nullptr || ! playing.load (std::memory_order_acquire))
        return;

    const auto totalSamples = reader->lengthInSamples;
    auto start = getEffectiveLoopStart();
    auto end = getEffectiveLoopEnd();

    if (end <= start)
    {
        start = 0;
        end = totalSamples;
    }

    if (end <= 0)
        return;

    auto pos = position.load (std::memory_order_relaxed);
    const int numSamples = buffer.getNumSamples();
    const bool sourceIsStereo = reader->numChannels > 1;

    int written = 0;

    while (written < numSamples)
    {
        if (pos < start || pos >= end)
            pos = start;

        const auto available = end - pos;
        const auto toRead = static_cast<int> (juce::jmin<juce::int64> (numSamples - written, available));

        if (toRead <= 0)
        {
            pos = start;
            continue;
        }

        reader->read (&buffer, written, toRead, pos, true, sourceIsStereo);

        // 单声道文件：复制到右声道，保证立体声输出
        if (! sourceIsStereo && buffer.getNumChannels() > 1)
            buffer.copyFrom (1, written, buffer.getReadPointer (0, written), toRead);

        pos += toRead;
        written += toRead;
    }

    position.store (pos, std::memory_order_release);
}

//==============================================================================
bool PlaybackProcessor::loadFile (const juce::File& file)
{
    stopPlayback();

    reader.reset();
    loadedFile = {};

    if (! file.existsAsFile())
        return false;

    auto stream = file.createInputStream();

    if (stream == nullptr)
        return false;

    auto* newReader = wavFormat.createReaderFor (stream.release(), true);

    if (newReader == nullptr)
        return false;

    reader.reset (newReader);
    loadedFile = file;

    position.store (0, std::memory_order_release);
    loopStart.store (0, std::memory_order_release);
    loopEnd.store (0, std::memory_order_release);

    return true;
}

void PlaybackProcessor::unload()
{
    stopPlayback();
    reader.reset();
    loadedFile = {};
}

void PlaybackProcessor::startPlayback()
{
    if (reader == nullptr)
        return;

    const auto start = getEffectiveLoopStart();
    const auto end = getEffectiveLoopEnd();
    auto pos = position.load (std::memory_order_relaxed);

    if (pos < start || pos >= end)
        position.store (start, std::memory_order_release);

    playing.store (true, std::memory_order_release);
}

void PlaybackProcessor::stopPlayback()
{
    playing.store (false, std::memory_order_release);
}

void PlaybackProcessor::setLoopRange (double startSeconds, double endSeconds)
{
    if (reader == nullptr || endSeconds <= startSeconds)
    {
        clearLoopRange();
        return;
    }

    const double sampleRate = juce::jmax (1.0, reader->sampleRate);
    const auto total = reader->lengthInSamples;

    const auto startSample = juce::jlimit<juce::int64> (0, total,
                                                        static_cast<juce::int64> (startSeconds * sampleRate));
    const auto endSample = juce::jlimit<juce::int64> (0, total,
                                                      static_cast<juce::int64> (endSeconds * sampleRate));

    loopStart.store (startSample, std::memory_order_release);
    loopEnd.store (endSample, std::memory_order_release);
}

void PlaybackProcessor::clearLoopRange()
{
    loopStart.store (0, std::memory_order_release);
    loopEnd.store (0, std::memory_order_release);
}

void PlaybackProcessor::setPositionSeconds (double seconds)
{
    if (reader == nullptr)
        return;

    const double sampleRate = juce::jmax (1.0, reader->sampleRate);
    const auto total = reader->lengthInSamples;
    const auto sample = juce::jlimit<juce::int64> (0, total,
                                                   static_cast<juce::int64> (seconds * sampleRate));

    position.store (sample, std::memory_order_release);
}

double PlaybackProcessor::getLengthSeconds() const
{
    if (reader == nullptr)
        return 0.0;

    return static_cast<double> (reader->lengthInSamples) / juce::jmax (1.0, reader->sampleRate);
}

double PlaybackProcessor::getPositionSeconds() const
{
    if (reader == nullptr)
        return 0.0;

    return static_cast<double> (position.load (std::memory_order_acquire))
             / juce::jmax (1.0, reader->sampleRate);
}

} // namespace minimixer
