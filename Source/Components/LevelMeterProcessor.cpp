#include "LevelMeterProcessor.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace minimixer
{

//==============================================================================
/** 滑动窗口的均方值缓冲区。

    每 64 个采样聚合成一个统计块，避免为每条电平表保存数秒的逐样本历史。
    所有块在 prepare 阶段分配，push/mean 不会申请内存。
*/
struct SquaredRingBuffer
{
    static constexpr size_t samplesPerBin = 64;

    struct Bin
    {
        float sum = 0.0f;
        int numSamples = 0;
    };

    void setSize (size_t newSize)
    {
        const auto newNumBins = (newSize + samplesPerBin - 1) / samplesPerBin;

        // 采样率降低时释放旧的大缓冲；尺寸不变则继续复用。
        if (newNumBins < data.size())
            std::vector<Bin>().swap (data);

        data.assign (newNumBins, Bin {});
        windowSamples = newSize;
        reset();
    }

    void reset()
    {
        std::fill (data.begin(), data.end(), Bin {});
        pos = 0;
        sampleCount = 0;
        sum = 0.0;
        pendingSum = 0.0;
        pendingCount = 0;
    }

    void push (double value) noexcept
    {
        if (data.empty())
            return;

        pendingSum += value;
        ++pendingCount;

        if (pendingCount < static_cast<int> (samplesPerBin))
            return;

        const auto& old = data[pos];
        sum -= old.sum;
        sampleCount -= static_cast<size_t> (old.numSamples);

        data[pos] = { static_cast<float> (pendingSum), pendingCount };
        sum += data[pos].sum;
        sampleCount += static_cast<size_t> (pendingCount);

        pendingSum = 0.0;
        pendingCount = 0;
        pos = (pos + 1) % data.size();
    }

    double mean() const noexcept
    {
        auto resultSum = sum + pendingSum;
        auto resultCount = sampleCount + static_cast<size_t> (pendingCount);

        if (resultCount == 0)
            return 0.0;

        // 聚合块可能跨过窗口边界。按样本数裁掉最旧块的多余份额，
        // 保持原来的窗口长度，同时仍包含尚未写满的最近统计块。
        auto excess = resultCount > windowSamples ? resultCount - windowSamples : size_t { 0 };
        size_t visited = 0;

        while (excess > 0 && visited < data.size())
        {
            const auto& oldest = data[(pos + visited) % data.size()];
            ++visited;

            if (oldest.numSamples <= 0)
                continue;

            const auto remove = juce::jmin (excess, static_cast<size_t> (oldest.numSamples));
            resultSum -= oldest.sum * (static_cast<double> (remove)
                                       / static_cast<double> (oldest.numSamples));
            resultCount -= remove;
            excess -= remove;
        }

        return resultCount > 0 ? resultSum / static_cast<double> (resultCount) : 0.0;
    }

    std::vector<Bin> data;
    size_t windowSamples = 0;
    size_t pos = 0;
    size_t sampleCount = 0;
    double sum = 0.0;
    double pendingSum = 0.0;
    int pendingCount = 0;
};

//==============================================================================
/** 多标准电平测量引擎。

    支持：
    - dBFS：每声道峰值
    - RMS：每声道 200ms 窗口均方根
    - LUFS-M：400ms 瞬间响度（EBU R128 K 计权）
    - LUFS-S：3s 短期响度（EBU R128 K 计权）
*/
class MeterMeasurement
{
public:
    using Result = LevelMeterProcessor::MeterData;

    void prepare (double newSampleRate)
    {
        sampleRate = newSampleRate;

        if (sampleRate <= 0.0)
        {
            prepared = false;
            return;
        }

        prepared = true;

        const auto rmsWindow   = static_cast<size_t> (std::ceil (sampleRate * rmsWindowMs   / 1000.0));
        const auto lufsMWindow = static_cast<size_t> (std::ceil (sampleRate * lufsMWindowMs / 1000.0));
        const auto lufsSWindow = static_cast<size_t> (std::ceil (sampleRate * lufsSWindowMs / 1000.0));

        rmsBuffer[0].setSize (rmsWindow);
        rmsBuffer[1].setSize (rmsWindow);
        lufsMBuffer.setSize (lufsMWindow);
        lufsSBuffer.setSize (lufsSWindow);

        for (int ch = 0; ch < 2; ++ch)
        {
            kHp[ch].setCoefficients (juce::IIRCoefficients::makeHighPass  (sampleRate, 41.0, 1.0));
            kHs[ch].setCoefficients (juce::IIRCoefficients::makeHighShelf (sampleRate, 1500.0, 1.0,
                                                                           juce::Decibels::decibelsToGain (4.0f)));
            kHp[ch].reset();
            kHs[ch].reset();
        }

        rmsBuffer[0].reset();
        rmsBuffer[1].reset();
        lufsMBuffer.reset();
        lufsSBuffer.reset();
    }

    Result process (const float* const* channelData, int numChannels, int numSamples)
    {
        Result result;

        if (! prepared || numSamples == 0 || numChannels == 0)
            return result;

        const int activeChannels = juce::jlimit (1, 2, numChannels);

        // dBFS 峰值
        for (int ch = 0; ch < activeChannels; ++ch)
        {
            float peak = 0.0f;
            auto* data = channelData[ch];

            for (int i = 0; i < numSamples; ++i)
                peak = juce::jmax (peak, std::abs (data[i]));

            result.dbfs[ch] = (peak <= 0.0f) ? silenceDb
                                             : juce::Decibels::gainToDecibels (peak, silenceDb);
        }

        // RMS / LUFS：逐样本更新滑动窗口
        for (int i = 0; i < numSamples; ++i)
        {
            double lufsSum = 0.0;

            for (int ch = 0; ch < activeChannels; ++ch)
            {
                const float sample = channelData[ch][i];
                const float k = kHs[ch].processSingleSampleRaw (kHp[ch].processSingleSampleRaw (sample));
                const double sq = static_cast<double> (k) * static_cast<double> (k);

                rmsBuffer[ch].push (sq);
                lufsSum += sq;
            }

            const double meanK = lufsSum / static_cast<double> (activeChannels);
            lufsMBuffer.push (meanK);
            lufsSBuffer.push (meanK);
        }

        for (int ch = 0; ch < activeChannels; ++ch)
            result.rms[ch] = meanSquaredToDb (rmsBuffer[ch].mean());

        result.lufsM = lufsMeanToLufs (lufsMBuffer.mean());
        result.lufsS = lufsMeanToLufs (lufsSBuffer.mean());

        return result;
    }

private:
    static constexpr float rmsWindowMs   = 200.0f;
    static constexpr float lufsMWindowMs = 400.0f;
    static constexpr float lufsSWindowMs = 3000.0f;
    static constexpr float silenceDb     = -60.0f;

    double sampleRate = 44100.0;
    bool prepared = false;

    std::array<SquaredRingBuffer, 2> rmsBuffer;
    SquaredRingBuffer lufsMBuffer;
    SquaredRingBuffer lufsSBuffer;

    std::array<juce::IIRFilter, 2> kHp;
    std::array<juce::IIRFilter, 2> kHs;

    static float meanSquaredToDb (double meanSq) noexcept
    {
        return (meanSq > 0.0) ? static_cast<float> (10.0 * std::log10 (meanSq)) : silenceDb;
    }

    static float lufsMeanToLufs (double meanSq) noexcept
    {
        return (meanSq > 0.0) ? static_cast<float> (-0.691 + 10.0 * std::log10 (meanSq)) : silenceDb;
    }
};

//==============================================================================
LevelMeterProcessor::LevelMeterProcessor (LevelCallback callback)
    : juce::AudioProcessor (juce::AudioProcessor::BusesProperties()
                                .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                                .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      levelCallback (std::move (callback)),
      measurement (std::make_unique<MeterMeasurement>())
{
}

LevelMeterProcessor::~LevelMeterProcessor() = default;

//==============================================================================
void LevelMeterProcessor::prepareToPlay (double sampleRate, int /*maximumExpectedSamplesPerBlock*/)
{
    measurement->prepare (sampleRate);
}

//==============================================================================
void LevelMeterProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& /*midiMessages*/)
{
    auto result = measurement->process (buffer.getArrayOfReadPointers(),
                                        buffer.getNumChannels(),
                                        buffer.getNumSamples());

    if (levelCallback != nullptr)
        levelCallback (result);
}

} // namespace minimixer
