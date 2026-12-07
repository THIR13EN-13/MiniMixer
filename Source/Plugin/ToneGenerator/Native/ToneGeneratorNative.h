#pragma once

// 不依赖 JUCE 的 VST3 音调发生器：直接基于 VST3 SDK 实现组件、编辑控制器与界面。

#include "pluginterfaces/base/fplatform.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/vstspeaker.h"
#include "public.sdk/source/vst/vstcomponent.h"

#include <atomic>

namespace minimixer
{
namespace tg
{

//==============================================================================
/** 插件参数，字段与旧版 XML 状态一一对应。 */
struct Parameters
{
    int   waveform          = 0;
    bool  antialias         = true;
    float frequency         = 440.0f;
    bool  wobble            = false;
    bool  logSweep          = false;
    float lengthSeconds     = 2.0f;
    float phaseShiftDegrees = 0.0f;
    float targetFrequency   = 880.0f;
    bool  enabled           = false;
    float levelDb           = 0.0f;
};

//==============================================================================
class ToneGeneratorView;

/** 单组件插件：同时实现 IComponent、IAudioProcessor 与 IEditController。 */
class ToneGeneratorPlugin final  : public Steinberg::Vst::Component,
                                   public Steinberg::Vst::IAudioProcessor,
                                   public Steinberg::Vst::IEditController
{
public:
    ToneGeneratorPlugin();
    ~ToneGeneratorPlugin() override;

    //--- IPluginBase（统一两个基类路径）
    Steinberg::tresult PLUGIN_API initialize (Steinberg::FUnknown* context) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API terminate () SMTG_OVERRIDE;

    //--- IComponent / IEditController 状态
    Steinberg::tresult PLUGIN_API setState (Steinberg::IBStream* state) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getState (Steinberg::IBStream* state) SMTG_OVERRIDE;

    //--- IAudioProcessor
    Steinberg::tresult PLUGIN_API setBusArrangements (Steinberg::Vst::SpeakerArrangement* inputs,
                                                      Steinberg::int32 numIns,
                                                      Steinberg::Vst::SpeakerArrangement* outputs,
                                                      Steinberg::int32 numOuts) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getBusArrangement (Steinberg::Vst::BusDirection dir,
                                                     Steinberg::int32 index,
                                                     Steinberg::Vst::SpeakerArrangement& arr) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API canProcessSampleSize (Steinberg::int32 symbolicSampleSize) SMTG_OVERRIDE;
    Steinberg::uint32  PLUGIN_API getLatencySamples () SMTG_OVERRIDE { return 0; }
    Steinberg::tresult PLUGIN_API setupProcessing (Steinberg::Vst::ProcessSetup& setup) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setProcessing (Steinberg::TBool state) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API process (Steinberg::Vst::ProcessData& data) SMTG_OVERRIDE;
    Steinberg::uint32  PLUGIN_API getTailSamples () SMTG_OVERRIDE { return 0; }

    //--- IEditController
    Steinberg::tresult PLUGIN_API setComponentState (Steinberg::IBStream* state) SMTG_OVERRIDE;
    Steinberg::int32   PLUGIN_API getParameterCount () SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getParameterInfo (Steinberg::int32 index,
                                                    Steinberg::Vst::ParameterInfo& info) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getParamStringByValue (Steinberg::Vst::ParamID id,
                                                         Steinberg::Vst::ParamValue valueNormalized,
                                                         Steinberg::Vst::String128 string) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getParamValueByString (Steinberg::Vst::ParamID, Steinberg::Vst::TChar*, Steinberg::Vst::ParamValue&) SMTG_OVERRIDE { return Steinberg::kResultFalse; }
    Steinberg::Vst::ParamValue PLUGIN_API normalizedParamToPlain (Steinberg::Vst::ParamID id,
                                                                  Steinberg::Vst::ParamValue value) SMTG_OVERRIDE;
    Steinberg::Vst::ParamValue PLUGIN_API plainParamToNormalized (Steinberg::Vst::ParamID id,
                                                                  Steinberg::Vst::ParamValue value) SMTG_OVERRIDE;
    Steinberg::Vst::ParamValue PLUGIN_API getParamNormalized (Steinberg::Vst::ParamID id) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setParamNormalized (Steinberg::Vst::ParamID id,
                                                      Steinberg::Vst::ParamValue value) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setComponentHandler (Steinberg::Vst::IComponentHandler* handler) SMTG_OVERRIDE;
    Steinberg::IPlugView* PLUGIN_API createView (Steinberg::FIDString name) SMTG_OVERRIDE;

    //--- 界面使用的参数读写
    Parameters getParameters() const;
    void setWaveform (int waveform);
    void setAntialias (bool enabled);
    void setFrequency (float hertz);
    void setWobble (bool enabled);
    void setLogSweep (bool enabled);
    void setLengthSeconds (float seconds);
    void setPhaseShiftDegrees (float degrees);
    void setTargetFrequency (float hertz);
    void setEnabled (bool enabled);
    void setLevelDb (float levelDb);

    //--- VST3 接口表
    OBJ_METHODS (ToneGeneratorPlugin, Component)
    DEFINE_INTERFACES
        DEF_INTERFACE (Steinberg::Vst::IComponent)
        DEF_INTERFACE (Steinberg::Vst::IAudioProcessor)
        DEF_INTERFACE (Steinberg::Vst::IEditController)
    END_DEFINE_INTERFACES (Component)
    REFCOUNT_METHODS (Component)

private:
    std::atomic<int>   waveform { 0 };
    std::atomic<bool>  antialias { true };
    std::atomic<float> frequency { 440.0f };
    std::atomic<bool>  wobble { false };
    std::atomic<bool>  logSweep { false };
    std::atomic<float> lengthSeconds { 2.0f };
    std::atomic<float> phaseShiftDegrees { 0.0f };
    std::atomic<float> targetFrequency { 880.0f };
    std::atomic<bool>  enabled { false };
    std::atomic<float> levelDb { 0.0f };

    double     currentSampleRate = 44100.0;
    double     oscillatorPhase = 0.0;
    double     modulationPhase = 0.0;
    std::uint32_t randomState = 0x9E3779B9u;
    float      pinkB0 = 0.0f, pinkB1 = 0.0f, pinkB2 = 0.0f;
    float      pinkB3 = 0.0f, pinkB4 = 0.0f, pinkB5 = 0.0f, pinkB6 = 0.0f;
    float      smoothedGain = 0.0f;
    float      gainStep = 0.0f;

    Steinberg::IPtr<Steinberg::Vst::IComponentHandler> componentHandler;

    void  resetDsp() noexcept;
    float nextRandom() noexcept;
    float renderSample (const Parameters& parameters) noexcept;
    static float polyBlep (double phase, double phaseIncrement) noexcept;

    //--- VST3 标准参数映射
    void   applyParamPlain (Steinberg::Vst::ParamID id, double plain) noexcept;
    double getParamPlain (Steinberg::Vst::ParamID id) const noexcept;

    ToneGeneratorPlugin (const ToneGeneratorPlugin&) = delete;
    ToneGeneratorPlugin& operator= (const ToneGeneratorPlugin&) = delete;
};

//==============================================================================
/** 插件工厂。 */
class ToneGeneratorFactory final  : public Steinberg::IPluginFactory
{
public:
    Steinberg::tresult PLUGIN_API queryInterface (const Steinberg::TUID iid, void** obj) SMTG_OVERRIDE;
    Steinberg::uint32  PLUGIN_API addRef () SMTG_OVERRIDE { return 1; }
    Steinberg::uint32  PLUGIN_API release () SMTG_OVERRIDE { return 1; }

    Steinberg::tresult PLUGIN_API getFactoryInfo (Steinberg::PFactoryInfo* info) SMTG_OVERRIDE;
    Steinberg::int32   PLUGIN_API countClasses () SMTG_OVERRIDE { return 1; }
    Steinberg::tresult PLUGIN_API getClassInfo (Steinberg::int32 index, Steinberg::PClassInfo* info) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API createInstance (Steinberg::FIDString cid,
                                                  Steinberg::FIDString iid,
                                                  void** obj) SMTG_OVERRIDE;
};

/** 插件类 ID。 */
extern const Steinberg::TUID toneGeneratorClassId;

} // namespace tg
} // namespace minimixer
