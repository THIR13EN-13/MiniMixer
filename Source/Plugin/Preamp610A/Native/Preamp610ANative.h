#pragma once

#include "Preamp610ADsp.h"

#include "public.sdk/source/vst/vstcomponent.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"

#include <atomic>

namespace minimixer {
namespace preamp610a {

constexpr Steinberg::Vst::ParamID pidInputSelect = 2101;
constexpr Steinberg::Vst::ParamID pidInputGain = 2102;
constexpr Steinberg::Vst::ParamID pidPolarity = 2103;
constexpr Steinberg::Vst::ParamID pidLowEq = 2104;
constexpr Steinberg::Vst::ParamID pidHighEq = 2105;
constexpr Steinberg::Vst::ParamID pidLevel = 2106;
constexpr Steinberg::Vst::ParamID pidOutput = 2107;
constexpr Steinberg::Vst::ParamID pidPower = 2108;
constexpr Steinberg::Vst::ParamID pidInputPad = 2109;
constexpr int parameterCount = 9;

extern const Steinberg::TUID preamp610aClassId;

class Preamp610AView;

class Preamp610APlugin final : public Steinberg::Vst::Component,
                               public Steinberg::Vst::IAudioProcessor,
                               public Steinberg::Vst::IEditController
{
public:
    Preamp610APlugin();
    ~Preamp610APlugin() override;

    Steinberg::tresult PLUGIN_API initialize(Steinberg::FUnknown*) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API terminate() SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setState(Steinberg::IBStream*) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getState(Steinberg::IBStream*) SMTG_OVERRIDE;

    Steinberg::tresult PLUGIN_API setBusArrangements(Steinberg::Vst::SpeakerArrangement*, Steinberg::int32,
                                                     Steinberg::Vst::SpeakerArrangement*, Steinberg::int32) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getBusArrangement(Steinberg::Vst::BusDirection, Steinberg::int32,
                                                     Steinberg::Vst::SpeakerArrangement&) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API canProcessSampleSize(Steinberg::int32) SMTG_OVERRIDE;
    Steinberg::uint32 PLUGIN_API getLatencySamples() SMTG_OVERRIDE { return 0; }
    Steinberg::tresult PLUGIN_API setupProcessing(Steinberg::Vst::ProcessSetup&) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setProcessing(Steinberg::TBool) SMTG_OVERRIDE { return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API process(Steinberg::Vst::ProcessData&) SMTG_OVERRIDE;
    Steinberg::uint32 PLUGIN_API getTailSamples() SMTG_OVERRIDE { return 0; }

    Steinberg::tresult PLUGIN_API setComponentState(Steinberg::IBStream*) SMTG_OVERRIDE;
    Steinberg::int32 PLUGIN_API getParameterCount() SMTG_OVERRIDE { return parameterCount; }
    Steinberg::tresult PLUGIN_API getParameterInfo(Steinberg::int32, Steinberg::Vst::ParameterInfo&) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getParamStringByValue(Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue,
                                                         Steinberg::Vst::String128) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getParamValueByString(Steinberg::Vst::ParamID, Steinberg::Vst::TChar*,
                                                         Steinberg::Vst::ParamValue&) SMTG_OVERRIDE
    { return Steinberg::kResultFalse; }
    Steinberg::Vst::ParamValue PLUGIN_API normalizedParamToPlain(Steinberg::Vst::ParamID,
                                                                  Steinberg::Vst::ParamValue) SMTG_OVERRIDE;
    Steinberg::Vst::ParamValue PLUGIN_API plainParamToNormalized(Steinberg::Vst::ParamID,
                                                                   Steinberg::Vst::ParamValue) SMTG_OVERRIDE;
    Steinberg::Vst::ParamValue PLUGIN_API getParamNormalized(Steinberg::Vst::ParamID) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setParamNormalized(Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setComponentHandler(Steinberg::Vst::IComponentHandler*) SMTG_OVERRIDE;
    Steinberg::IPlugView* PLUGIN_API createView(Steinberg::FIDString) SMTG_OVERRIDE;

    DspParameters parameters() const noexcept;
    void setParameterFromEditor(Steinberg::Vst::ParamID, double);
    void beginParameterGesture(Steinberg::Vst::ParamID);
    void endParameterGesture(Steinberg::Vst::ParamID);

    OBJ_METHODS(Preamp610APlugin, Component)
    DEFINE_INTERFACES
        DEF_INTERFACE(Steinberg::Vst::IComponent)
        DEF_INTERFACE(Steinberg::Vst::IAudioProcessor)
        DEF_INTERFACE(Steinberg::Vst::IEditController)
    END_DEFINE_INTERFACES(Component)
    REFCOUNT_METHODS(Component)

private:
    std::atomic<double> inputSelect { 0.0 };
    std::atomic<double> inputGain { 0.0 };
    std::atomic<double> polarity { 0.0 };
    std::atomic<double> lowEq { 0.5 };
    std::atomic<double> highEq { 1.0 / 3.0 };
    std::atomic<double> level { 0.380584716797 };
    std::atomic<double> output { 0.5 };
    std::atomic<double> power { 1.0 };
    std::atomic<double> inputPad { 0.0 };

    double sampleRate = 48000.0;
    Steinberg::Vst::SpeakerArrangement arrangement = Steinberg::Vst::SpeakerArr::kStereo;
    Preamp610ADsp dsp;
    Steinberg::IPtr<Steinberg::Vst::IComponentHandler> componentHandler;

    void applyNormalized(Steinberg::Vst::ParamID, double) noexcept;
};

class Preamp610AFactory final : public Steinberg::IPluginFactory
{
public:
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID, void**) SMTG_OVERRIDE;
    Steinberg::uint32 PLUGIN_API addRef() override { return ++refCount; }
    Steinberg::uint32 PLUGIN_API release() override { return --refCount; }
    Steinberg::tresult PLUGIN_API getFactoryInfo(Steinberg::PFactoryInfo*) SMTG_OVERRIDE;
    Steinberg::int32 PLUGIN_API countClasses() override { return 1; }
    Steinberg::tresult PLUGIN_API getClassInfo(Steinberg::int32, Steinberg::PClassInfo*) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API createInstance(Steinberg::FIDString, Steinberg::FIDString, void**) SMTG_OVERRIDE;
private:
    Steinberg::uint32 refCount = 1;
};

} // namespace preamp610a
} // namespace minimixer
