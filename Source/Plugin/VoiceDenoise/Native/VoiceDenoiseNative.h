#pragma once

#include "MonoDenoiseEngine.h"

#include "pluginterfaces/base/fplatform.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/vstspeaker.h"
#include "public.sdk/source/vst/vstcomponent.h"

#include <array>
#include <atomic>

namespace minimixer
{
namespace vd
{

class VoiceDenoisePlugin final : public Steinberg::Vst::Component,
                                 public Steinberg::Vst::IAudioProcessor,
                                 public Steinberg::Vst::IEditController
{
public:
    VoiceDenoisePlugin();
    ~VoiceDenoisePlugin() override;

    Steinberg::tresult PLUGIN_API initialize (Steinberg::FUnknown* context) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API terminate() SMTG_OVERRIDE;

    Steinberg::tresult PLUGIN_API setState (Steinberg::IBStream* state) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getState (Steinberg::IBStream* state) SMTG_OVERRIDE;

    Steinberg::tresult PLUGIN_API setBusArrangements (
        Steinberg::Vst::SpeakerArrangement* inputs, Steinberg::int32 numIns,
        Steinberg::Vst::SpeakerArrangement* outputs, Steinberg::int32 numOuts) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getBusArrangement (
        Steinberg::Vst::BusDirection dir, Steinberg::int32 index,
        Steinberg::Vst::SpeakerArrangement& arr) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API canProcessSampleSize (Steinberg::int32 symbolicSampleSize) SMTG_OVERRIDE;
    Steinberg::uint32 PLUGIN_API getLatencySamples() SMTG_OVERRIDE { return 0; }
    Steinberg::tresult PLUGIN_API setupProcessing (Steinberg::Vst::ProcessSetup& setup) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setProcessing (Steinberg::TBool state) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API process (Steinberg::Vst::ProcessData& data) SMTG_OVERRIDE;
    Steinberg::uint32 PLUGIN_API getTailSamples() SMTG_OVERRIDE { return 0; }

    Steinberg::tresult PLUGIN_API setComponentState (Steinberg::IBStream* state) SMTG_OVERRIDE;
    Steinberg::int32 PLUGIN_API getParameterCount() SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getParameterInfo (
        Steinberg::int32 index, Steinberg::Vst::ParameterInfo& info) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getParamStringByValue (
        Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue valueNormalized,
        Steinberg::Vst::String128 string) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getParamValueByString (
        Steinberg::Vst::ParamID, Steinberg::Vst::TChar*, Steinberg::Vst::ParamValue&) SMTG_OVERRIDE
    {
        return Steinberg::kResultFalse;
    }
    Steinberg::Vst::ParamValue PLUGIN_API normalizedParamToPlain (
        Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value) SMTG_OVERRIDE;
    Steinberg::Vst::ParamValue PLUGIN_API plainParamToNormalized (
        Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value) SMTG_OVERRIDE;
    Steinberg::Vst::ParamValue PLUGIN_API getParamNormalized (Steinberg::Vst::ParamID id) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setParamNormalized (
        Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setComponentHandler (
        Steinberg::Vst::IComponentHandler* handler) SMTG_OVERRIDE;
    Steinberg::IPlugView* PLUGIN_API createView (Steinberg::FIDString name) SMTG_OVERRIDE;

    Parameters getParameters() const noexcept;
    void beginParameterEdit (Steinberg::Vst::ParamID id);
    void performParameterEdit (Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value);
    void endParameterEdit (Steinberg::Vst::ParamID id);

    float getBandReductionDb (std::size_t band) const noexcept;
    std::size_t getBandCount() const noexcept { return static_cast<std::size_t> (currentBandCount.load()); }
    float getInputLevelDb() const noexcept { return inputLevelDb.load(); }
    float getOutputLevelDb() const noexcept { return outputLevelDb.load(); }
    float getVoiceActivity() const noexcept { return voiceActivity.load(); }
    float getNoiseSimilarity() const noexcept { return noiseSimilarity.load(); }
    float getVoiceSimilarity() const noexcept { return voiceSimilarity.load(); }
    bool isNoiseProfileReady() const noexcept { return noiseProfileReady.load(); }
    bool isModelAvailable() const noexcept { return modelAvailable.load(); }

    void toggleNoiseLearning() noexcept { learnCommand.store (static_cast<int> (LearningCommand::toggleNoise)); }
    void toggleVoiceLearning() noexcept { learnCommand.store (static_cast<int> (LearningCommand::toggleVoice)); }
    void resetCurrentModeLearning() noexcept { learnCommand.store (static_cast<int> (LearningCommand::resetCurrentMode)); }
    int getLearningKind() const noexcept { return learningKind.load(); }
    int getLearningMessage() const noexcept { return learningMessage.load(); }
    int getLearningAcceptedFrames() const noexcept { return learningAcceptedFrames.load(); }
    int getLearningPendingFrames() const noexcept { return learningPendingFrames.load(); }
    int getLearningTargetFrames() const noexcept { return learningTargetFrames.load(); }
    bool isNoiseLearned() const noexcept { return noiseLearned.load(); }
    bool isVoiceLearned() const noexcept { return voiceLearned.load(); }

    OBJ_METHODS (VoiceDenoisePlugin, Component)
    DEFINE_INTERFACES
        DEF_INTERFACE (Steinberg::Vst::IComponent)
        DEF_INTERFACE (Steinberg::Vst::IAudioProcessor)
        DEF_INTERFACE (Steinberg::Vst::IEditController)
    END_DEFINE_INTERFACES (Component)
    REFCOUNT_METHODS (Component)

private:
    void applyParamPlain (Steinberg::Vst::ParamID id, double plain) noexcept;
    double getParamPlain (Steinberg::Vst::ParamID id) const noexcept;
    void publishMeters (float inputPeak, float outputPeak, bool bypassed) noexcept;

    std::atomic<float> amountPercent { 80.0f };
    std::atomic<float> maxReductionDb { 24.0f };
    std::atomic<bool> adaptive { false };
    std::atomic<float> speechProtectPercent { 55.0f };
    std::atomic<bool> bypass { false };
    std::atomic<int> bandModeIndex { 0 };
    std::atomic<float> lowCutHz { 40.0f };
    std::atomic<bool> lowPerformance { true };
    std::atomic<int> currentBandCount { static_cast<int> (defaultNoiseBandCount) };
    std::array<std::atomic<float>, maxNoiseBandCount> bandReductionDb {};
    std::atomic<float> inputLevelDb { -60.0f };
    std::atomic<float> outputLevelDb { -60.0f };
    std::atomic<float> voiceActivity { 0.0f };
    std::atomic<float> noiseSimilarity { 0.0f };
    std::atomic<float> voiceSimilarity { 0.0f };
    std::atomic<bool> noiseProfileReady { false };
    std::atomic<bool> modelAvailable { true };
    std::atomic<int> learnCommand { 0 };
    std::atomic<int> learningKind { 0 };
    std::atomic<int> learningMessage { 0 };
    std::atomic<int> learningAcceptedFrames { 0 };
    std::atomic<int> learningPendingFrames { 0 };
    std::atomic<int> learningTargetFrames { learningRequiredFrames };
    std::atomic<bool> noiseLearned { false };
    std::atomic<bool> voiceLearned { false };

    Steinberg::Vst::SpeakerArrangement currentArrangement = Steinberg::Vst::SpeakerArr::kStereo;
    MonoDenoiseEngine engine;
    Steinberg::IPtr<Steinberg::Vst::IComponentHandler> componentHandler;

    VoiceDenoisePlugin (const VoiceDenoisePlugin&) = delete;
    VoiceDenoisePlugin& operator= (const VoiceDenoisePlugin&) = delete;
};

class VoiceDenoiseFactory final : public Steinberg::IPluginFactory
{
public:
    Steinberg::tresult PLUGIN_API queryInterface (const Steinberg::TUID iid, void** obj) SMTG_OVERRIDE;
    Steinberg::uint32 PLUGIN_API addRef() SMTG_OVERRIDE { return 1; }
    Steinberg::uint32 PLUGIN_API release() SMTG_OVERRIDE { return 1; }

    Steinberg::tresult PLUGIN_API getFactoryInfo (Steinberg::PFactoryInfo* info) SMTG_OVERRIDE;
    Steinberg::int32 PLUGIN_API countClasses() SMTG_OVERRIDE { return 1; }
    Steinberg::tresult PLUGIN_API getClassInfo (Steinberg::int32 index, Steinberg::PClassInfo* info) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API createInstance (
        Steinberg::FIDString cid, Steinberg::FIDString iid, void** obj) SMTG_OVERRIDE;
};

extern const Steinberg::TUID voiceDenoiseClassId;

} // namespace vd
} // namespace minimixer
