#pragma once

// 不依赖 JUCE 的 VST3 限制器/压缩器：直接基于 VST3 SDK 实现组件、编辑控制器与界面。

#include "pluginterfaces/base/fplatform.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/vstspeaker.h"
#include "public.sdk/source/vst/vstcomponent.h"

#include <array>
#include <atomic>
#include <vector>

namespace minimixer
{
namespace lm
{

//==============================================================================
/** 插件参数，字段与旧版 XML 状态一一对应。 */
struct Parameters
{
    float ceilingDb   = 0.0f;
    float thresholdDb = -6.0f;
    float ratio       = 100.0f;
    float attackMs    = 1.0f;
    float releaseMs   = 100.0f;
    float lookAheadMs = 0.0f;
};

//==============================================================================
class LimiterView;

/** 单组件插件：同时实现 IComponent、IAudioProcessor 与 IEditController。 */
class LimiterPlugin final  : public Steinberg::Vst::Component,
                             public Steinberg::Vst::IAudioProcessor,
                             public Steinberg::Vst::IEditController
{
public:
    LimiterPlugin();
    ~LimiterPlugin() override;

    //--- IPluginBase
    Steinberg::tresult PLUGIN_API initialize (Steinberg::FUnknown* context) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API terminate () SMTG_OVERRIDE;

    //--- 状态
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
    Steinberg::uint32  PLUGIN_API getLatencySamples () SMTG_OVERRIDE { return latencySamples.load(); }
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
    void setCeilingDb (float value);
    void setThresholdDb (float value);
    void setRatio (float value);
    void setAttackMs (float value);
    void setReleaseMs (float value);
    void setLookAheadMs (float value);

    bool  getDarkVuMeter() const          { return darkVuMeter.load(); }
    void  setDarkVuMeter (bool dark);
    bool  getCompressorEnabled() const    { return compressorEnabled.load(); }
    void  setCompressorEnabled (bool enabled);
    float getGainReductionDb() const      { return gainReductionDb.load(); }
    float getOutputLevelDb() const        { return outputLevelDb.load(); }

    //--- VST3 接口表
    OBJ_METHODS (LimiterPlugin, Component)
    DEFINE_INTERFACES
        DEF_INTERFACE (Steinberg::Vst::IComponent)
        DEF_INTERFACE (Steinberg::Vst::IAudioProcessor)
        DEF_INTERFACE (Steinberg::Vst::IEditController)
    END_DEFINE_INTERFACES (Component)
    REFCOUNT_METHODS (Component)

private:
    std::atomic<float> ceilingDb { 0.0f };
    std::atomic<float> thresholdDb { -6.0f };
    std::atomic<float> ratio { 100.0f };
    std::atomic<float> limiterRatio { 100.0f };
    std::atomic<float> compressorRatio { 20.0f };
    std::atomic<float> attackMs { 1.0f };
    std::atomic<float> releaseMs { 100.0f };
    std::atomic<float> lookAheadMs { 0.0f };
    std::atomic<bool>  darkVuMeter { true };
    std::atomic<bool>  compressorEnabled { false };
    std::atomic<float> gainReductionDb { 0.0f };
    std::atomic<float> outputLevelDb { -60.0f };
    std::atomic<Steinberg::uint32> latencySamples { 0 };

    double currentSampleRate = 44100.0;
    float  compressorGain = 1.0f;
    float  safetyGain = 1.0f;
    float  attackCoefficient = 0.0f;
    float  releaseCoefficient = 0.0f;
    std::array<std::vector<float>, 2> delayBuffer;
    int    delayWritePosition = 0;

    Steinberg::IPtr<Steinberg::Vst::IComponentHandler> componentHandler;

    void resetDsp() noexcept;

    //--- VST3 标准参数映射
    void   applyParamPlain (Steinberg::Vst::ParamID id, double plain) noexcept;
    double getParamPlain (Steinberg::Vst::ParamID id) const noexcept;

    LimiterPlugin (const LimiterPlugin&) = delete;
    LimiterPlugin& operator= (const LimiterPlugin&) = delete;
};

//==============================================================================
/** 插件工厂。 */
class LimiterFactory final  : public Steinberg::IPluginFactory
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
extern const Steinberg::TUID limiterClassId;

} // namespace lm
} // namespace minimixer
