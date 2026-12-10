#include "CausalVoiceModel.h"

#include "VoiceDenoiseModelWeights.h"
#include "VoiceDenoiseModelWeights64.h"

#include <cmath>

namespace minimixer
{
namespace vd
{

struct VoiceModelLayer
{
    int inputSize;
    int hiddenSize;
    const float* weightIh;
    const float* weightHh;
    const float* biasIh;
    const float* biasHh;
};

struct VoiceModelDescriptor
{
    int bandCount;
    int outputSize;
    bool available;
    VoiceModelLayer layer0;
    VoiceModelLayer layer1;
    const float* weightOut;
    const float* biasOut;
};

static_assert (modelInputSize == 192 && modelHiddenSize == 96
               && modelBandCount == 32 && modelOutputSize == 33,
               "32-band protect model dimensions mismatch (expecting 192-dim 64-band input)");
static_assert (VoiceDenoiseModel64::treeLevels == 6
               && VoiceDenoiseModel64::bandCount == 64
               && VoiceDenoiseModel64::featureDim == 192
               && VoiceDenoiseModel64::hiddenSize == 96
               && VoiceDenoiseModel64::outputSize == 65,
               "64-band detail model dimensions mismatch");

static_assert (sizeof (modelWeightIh) == 3 * 96 * 192 * sizeof (float)
               && sizeof (modelWeightHh) == 3 * 96 * 96 * sizeof (float)
               && sizeof (modelBiasIh) == 3 * 96 * sizeof (float)
               && sizeof (modelBiasHh) == 3 * 96 * sizeof (float)
               && sizeof (modelWeightIhL1) == 3 * 96 * 96 * sizeof (float)
               && sizeof (modelWeightHhL1) == 3 * 96 * 96 * sizeof (float)
               && sizeof (modelBiasIhL1) == 3 * 96 * sizeof (float)
               && sizeof (modelBiasHhL1) == 3 * 96 * sizeof (float)
               && sizeof (modelWeightOut) == 33 * 96 * sizeof (float)
               && sizeof (modelBiasOut) == 33 * sizeof (float),
               "32-band protect model weight layout mismatch");
static_assert (sizeof (VoiceDenoiseModel64::modelWeightIh) == 3 * 96 * 192 * sizeof (float)
               && sizeof (VoiceDenoiseModel64::modelWeightHh) == 3 * 96 * 96 * sizeof (float)
               && sizeof (VoiceDenoiseModel64::modelBiasIh) == 3 * 96 * sizeof (float)
               && sizeof (VoiceDenoiseModel64::modelBiasHh) == 3 * 96 * sizeof (float)
               && sizeof (VoiceDenoiseModel64::modelWeightIhL1) == 3 * 96 * 96 * sizeof (float)
               && sizeof (VoiceDenoiseModel64::modelWeightHhL1) == 3 * 96 * 96 * sizeof (float)
               && sizeof (VoiceDenoiseModel64::modelBiasIhL1) == 3 * 96 * sizeof (float)
               && sizeof (VoiceDenoiseModel64::modelBiasHhL1) == 3 * 96 * sizeof (float)
               && sizeof (VoiceDenoiseModel64::modelWeightOut) == 65 * 96 * sizeof (float)
               && sizeof (VoiceDenoiseModel64::modelBiasOut) == 65 * sizeof (float),
               "64-band detail model weight layout mismatch");

namespace
{
    const VoiceModelDescriptor descriptor32
    {
        modelBandCount, modelOutputSize, hasEmbeddedModel,
        { modelInputSize, modelHiddenSize,
          modelWeightIh, modelWeightHh, modelBiasIh, modelBiasHh },
        { modelHiddenSize, modelHiddenSize,
          modelWeightIhL1, modelWeightHhL1, modelBiasIhL1, modelBiasHhL1 },
        modelWeightOut, modelBiasOut
    };

    const VoiceModelDescriptor descriptor64
    {
        VoiceDenoiseModel64::bandCount, VoiceDenoiseModel64::outputSize,
        VoiceDenoiseModel64::hasEmbeddedModel,
        { VoiceDenoiseModel64::featureDim, VoiceDenoiseModel64::hiddenSize,
          VoiceDenoiseModel64::modelWeightIh, VoiceDenoiseModel64::modelWeightHh,
          VoiceDenoiseModel64::modelBiasIh, VoiceDenoiseModel64::modelBiasHh },
        { VoiceDenoiseModel64::hiddenSize, VoiceDenoiseModel64::hiddenSize,
          VoiceDenoiseModel64::modelWeightIhL1, VoiceDenoiseModel64::modelWeightHhL1,
          VoiceDenoiseModel64::modelBiasIhL1, VoiceDenoiseModel64::modelBiasHhL1 },
        VoiceDenoiseModel64::modelWeightOut, VoiceDenoiseModel64::modelBiasOut
    };

    const VoiceModelDescriptor& getDescriptor (std::size_t bandCount) noexcept
    {
        if (bandCount == 64)
            return descriptor64;

        return descriptor32;
    }

    inline float sigmoid (float value) noexcept
    {
        if (value >= 0.0f)
            return 1.0f / (1.0f + std::exp (-value));

        const float exponential = std::exp (value);
        return exponential / (1.0f + exponential);
    }

    void gruStep (const float* input, const VoiceModelLayer& layer,
                  const float* prevHidden, float* newHidden,
                  float* inputTerms, float* recurrentTerms) noexcept
    {
        const int inputSize = layer.inputSize;
        const int hiddenSize = layer.hiddenSize;
        const int gateSize = hiddenSize * 3;

        for (int row = 0; row < gateSize; ++row)
        {
            float inputValue = layer.biasIh[row];
            float recurrentValue = layer.biasHh[row];
            const float* inputWeights = layer.weightIh + row * inputSize;

            for (int column = 0; column < inputSize; ++column)
                inputValue += inputWeights[column] * input[column];

            const float* hiddenWeights = layer.weightHh + row * hiddenSize;

            for (int column = 0; column < hiddenSize; ++column)
                recurrentValue += hiddenWeights[column] * prevHidden[column];

            inputTerms[row] = inputValue;
            recurrentTerms[row] = recurrentValue;
        }

        for (int unit = 0; unit < hiddenSize; ++unit)
        {
            const float resetGate = sigmoid (inputTerms[unit] + recurrentTerms[unit]);
            const float updateGate = sigmoid (
                inputTerms[hiddenSize + unit] + recurrentTerms[hiddenSize + unit]);
            const float candidate = std::tanh (
                inputTerms[hiddenSize * 2 + unit]
                + resetGate * recurrentTerms[hiddenSize * 2 + unit]);
            newHidden[unit] = (1.0f - updateGate) * candidate + updateGate * prevHidden[unit];
        }
    }
}

CausalVoiceModel::CausalVoiceModel() noexcept
{
    prepare (defaultNoiseBandCount);
}

void CausalVoiceModel::prepare (std::size_t bandCount) noexcept
{
    descriptor = &getDescriptor (bandCount);
    reset();
}

void CausalVoiceModel::reset() noexcept
{
    hiddenLayer0.fill (0.0f);
    hiddenLayer1.fill (0.0f);
    nextHidden.fill (0.0f);
    inputTerms.fill (0.0f);
    recurrentTerms.fill (0.0f);
    output.bandSpeechProbability.fill (1.0f);
    output.globalVoiceProbability = 0.0f;
}

bool CausalVoiceModel::isAvailable() const noexcept
{
    return descriptor != nullptr && descriptor->available;
}

const VoiceModelOutput& CausalVoiceModel::process (
    const std::array<float, maxModelFeatureSize>& features) noexcept
{
    output.bandSpeechProbability.fill (1.0f);
    output.globalVoiceProbability = 0.0f;

    if (! isAvailable())
        return output;

    // 第一层：输入为当前特征帧；第二层：输入为第一层同时间步的输出
    gruStep (features.data(), descriptor->layer0, hiddenLayer0.data(),
             nextHidden.data(), inputTerms.data(), recurrentTerms.data());
    hiddenLayer0 = nextHidden;

    gruStep (hiddenLayer0.data(), descriptor->layer1, hiddenLayer1.data(),
             nextHidden.data(), inputTerms.data(), recurrentTerms.data());
    hiddenLayer1 = nextHidden;

    const int bandCount = descriptor->bandCount;
    const int hiddenSize = descriptor->layer1.hiddenSize;
    const float* hidden = hiddenLayer1.data();

    for (int band = 0; band < bandCount; ++band)
    {
        float value = descriptor->biasOut[band];

        for (int unit = 0; unit < hiddenSize; ++unit)
            value += descriptor->weightOut[band * hiddenSize + unit] * hidden[unit];

        output.bandSpeechProbability[static_cast<std::size_t> (band)] = sigmoid (value);
    }

    float voiceLogit = descriptor->biasOut[bandCount];

    for (int unit = 0; unit < hiddenSize; ++unit)
        voiceLogit += descriptor->weightOut[bandCount * hiddenSize + unit] * hidden[unit];

    output.globalVoiceProbability = sigmoid (voiceLogit);
    return output;
}

} // namespace vd
} // namespace minimixer
