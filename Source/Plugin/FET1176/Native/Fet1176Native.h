#pragma once

#include "Fet1176Dsp.h"

#include "public.sdk/source/vst/vstcomponent.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"

#include <atomic>
#include <vector>

namespace minimixer {
namespace fet1176 {

constexpr Steinberg::Vst::ParamID pidInput = 1101;
constexpr Steinberg::Vst::ParamID pidOutput = 1102;
constexpr Steinberg::Vst::ParamID pidAttack = 1103;
constexpr Steinberg::Vst::ParamID pidRelease = 1104;
constexpr Steinberg::Vst::ParamID pidRatio4 = 1105;
constexpr Steinberg::Vst::ParamID pidRatio8 = 1106;
constexpr Steinberg::Vst::ParamID pidRatio12 = 1107;
constexpr Steinberg::Vst::ParamID pidRatio20 = 1108;
constexpr Steinberg::Vst::ParamID pidPower = 1109;
constexpr Steinberg::Vst::ParamID pidQuality = 1110;
constexpr Steinberg::Vst::ParamID pidGrMeter = 1111;
constexpr Steinberg::Vst::ParamID pidOutputMeter = 1112;
constexpr Steinberg::Vst::ParamID pidRatioAll = 1113;
constexpr Steinberg::Vst::ParamID pidLink = 1114;
constexpr Steinberg::Vst::ParamID pidInputMeter = 1115;
constexpr int parameterCount = 15;
constexpr int storedParameterCount = 12;

extern const Steinberg::TUID fet1176ProcessorClassId;

class Fet1176View;

class Fet1176Plugin final : public Steinberg::Vst::Component,
                            public Steinberg::Vst::IAudioProcessor,
                            public Steinberg::Vst::IEditController
{
public:
    Fet1176Plugin();
    ~Fet1176Plugin() override;

    Steinberg::tresult PLUGIN_API initialize (Steinberg::FUnknown*) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API terminate() SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setState (Steinberg::IBStream*) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getState (Steinberg::IBStream*) SMTG_OVERRIDE;

    Steinberg::tresult PLUGIN_API setBusArrangements (Steinberg::Vst::SpeakerArrangement*, Steinberg::int32,
                                                      Steinberg::Vst::SpeakerArrangement*, Steinberg::int32) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getBusArrangement (Steinberg::Vst::BusDirection, Steinberg::int32,
                                                     Steinberg::Vst::SpeakerArrangement&) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API canProcessSampleSize (Steinberg::int32) SMTG_OVERRIDE;
    Steinberg::uint32 PLUGIN_API getLatencySamples() SMTG_OVERRIDE { return 0; }
    Steinberg::tresult PLUGIN_API setupProcessing (Steinberg::Vst::ProcessSetup&) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setProcessing (Steinberg::TBool) SMTG_OVERRIDE { return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API process (Steinberg::Vst::ProcessData&) SMTG_OVERRIDE;
    Steinberg::uint32 PLUGIN_API getTailSamples() SMTG_OVERRIDE { return 0; }

    Steinberg::tresult PLUGIN_API setComponentState (Steinberg::IBStream*) SMTG_OVERRIDE;
    Steinberg::int32 PLUGIN_API getParameterCount() SMTG_OVERRIDE { return parameterCount; }
    Steinberg::tresult PLUGIN_API getParameterInfo (Steinberg::int32, Steinberg::Vst::ParameterInfo&) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getParamStringByValue (Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue,
                                                         Steinberg::Vst::String128) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getParamValueByString (Steinberg::Vst::ParamID, Steinberg::Vst::TChar*,
                                                          Steinberg::Vst::ParamValue&) SMTG_OVERRIDE
    { return Steinberg::kResultFalse; }
    Steinberg::Vst::ParamValue PLUGIN_API normalizedParamToPlain (Steinberg::Vst::ParamID,
                                                                  Steinberg::Vst::ParamValue) SMTG_OVERRIDE;
    Steinberg::Vst::ParamValue PLUGIN_API plainParamToNormalized (Steinberg::Vst::ParamID,
                                                                   Steinberg::Vst::ParamValue) SMTG_OVERRIDE;
    Steinberg::Vst::ParamValue PLUGIN_API getParamNormalized (Steinberg::Vst::ParamID) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setParamNormalized (Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setComponentHandler (Steinberg::Vst::IComponentHandler*) SMTG_OVERRIDE;
    Steinberg::IPlugView* PLUGIN_API createView (Steinberg::FIDString) SMTG_OVERRIDE;

    DspParameters parameters() const noexcept;
    float gainReductionDb() const noexcept
    { return grMeter.load (std::memory_order_relaxed); }
    float outputLevelDb() const noexcept
    { return outputMeter.load (std::memory_order_relaxed); }
    float inputLevelDb() const noexcept
    { return inputMeter.load (std::memory_order_relaxed); }

    void beginParameterGesture (Steinberg::Vst::ParamID);
    void setParameterFromEditor (Steinberg::Vst::ParamID, double normalized);
    void selectRatioFromEditor (Steinberg::Vst::ParamID);
    void endParameterGesture (Steinberg::Vst::ParamID);
    void setLinkedPanelFromEditor (Steinberg::Vst::ParamID movedId, double normalized,
                                   bool notify = true);
    void beginLinkedGesture (Steinberg::Vst::ParamID movedId);
    void endLinkedGesture (Steinberg::Vst::ParamID movedId);

    OBJ_METHODS (Fet1176Plugin, Component)
    DEFINE_INTERFACES
        DEF_INTERFACE (Steinberg::Vst::IComponent)
        DEF_INTERFACE (Steinberg::Vst::IAudioProcessor)
        DEF_INTERFACE (Steinberg::Vst::IEditController)
    END_DEFINE_INTERFACES (Component)
    REFCOUNT_METHODS (Component)

private:
    std::atomic<float> input { 3.75f }; // normalized 0.375（30 档）× 10
    std::atomic<float> outputDb { 0.625f }; // normalized 0.625（18 档）
    std::atomic<float> attack { 1.0f / 3.0f }; // 刻度 3
    std::atomic<float> releasePosition { 0.5f }; // 12 点方向
    std::atomic<unsigned> ratioMask { 1u };
    std::atomic<int> quality { 0 }; // 仅保留旧状态 ID；音频始终 1x。
    std::atomic<bool> power { true };
    std::atomic<bool> linkInputOutput { false };
    std::atomic<float> grMeter { 0.0f };
    std::atomic<float> inputMeter { -60.0f };
    std::atomic<float> outputMeter { -60.0f };

    double sampleRate = 48000.0;
    Fet1176Dsp dsp;
    std::vector<float> monoDownmix;
    Steinberg::IPtr<Steinberg::Vst::IComponentHandler> componentHandler;

    void applyPlain (Steinberg::Vst::ParamID, double) noexcept;
    double plainValue (Steinberg::Vst::ParamID) const noexcept;
};

class Fet1176Factory final : public Steinberg::IPluginFactory
{
public:
    Steinberg::tresult PLUGIN_API queryInterface (const Steinberg::TUID, void**) SMTG_OVERRIDE;
    Steinberg::uint32 PLUGIN_API addRef() override { return ++refCount; }
    Steinberg::uint32 PLUGIN_API release() override { return --refCount; }
    Steinberg::tresult PLUGIN_API getFactoryInfo (Steinberg::PFactoryInfo*) SMTG_OVERRIDE;
    Steinberg::int32 PLUGIN_API countClasses() override { return 1; }
    Steinberg::tresult PLUGIN_API getClassInfo (Steinberg::int32, Steinberg::PClassInfo*) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API createInstance (Steinberg::FIDString, Steinberg::FIDString, void**) SMTG_OVERRIDE;
private:
    Steinberg::uint32 refCount = 1;
};

} // namespace fet1176
} // namespace minimixer
