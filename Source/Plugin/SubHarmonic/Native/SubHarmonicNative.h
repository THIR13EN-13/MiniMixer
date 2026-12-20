#pragma once

// SpatialMixer SUB 功能的独立 VST3：立体声输入 / 输出，不依赖 JUCE。

#include "SubHarmonicDsp.h"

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
namespace subharmonic
{

class SubHarmonicView;

/** 单组件插件：同时实现 IComponent、IAudioProcessor 与 IEditController。 */
class SubHarmonicPlugin final : public Steinberg::Vst::Component,
                                public Steinberg::Vst::IAudioProcessor,
                                public Steinberg::Vst::IEditController
{
public:
    SubHarmonicPlugin();
    ~SubHarmonicPlugin() override = default;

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
    Steinberg::tresult PLUGIN_API canProcessSampleSize (
        Steinberg::int32 symbolicSampleSize) SMTG_OVERRIDE;
    Steinberg::uint32 PLUGIN_API getLatencySamples() SMTG_OVERRIDE { return 0; }
    Steinberg::tresult PLUGIN_API setupProcessing (
        Steinberg::Vst::ProcessSetup& setup) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setProcessing (Steinberg::TBool state) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API process (Steinberg::Vst::ProcessData& data) SMTG_OVERRIDE;
    Steinberg::uint32 PLUGIN_API getTailSamples() SMTG_OVERRIDE { return 0; }

    Steinberg::tresult PLUGIN_API setComponentState (Steinberg::IBStream* state) SMTG_OVERRIDE;
    Steinberg::int32 PLUGIN_API getParameterCount() SMTG_OVERRIDE { return paramCount; }
    Steinberg::tresult PLUGIN_API getParameterInfo (
        Steinberg::int32 index, Steinberg::Vst::ParameterInfo& info) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getParamStringByValue (
        Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue valueNormalized,
        Steinberg::Vst::String128 string) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getParamValueByString (
        Steinberg::Vst::ParamID id, Steinberg::Vst::TChar* text,
        Steinberg::Vst::ParamValue& valueNormalized) SMTG_OVERRIDE;
    Steinberg::Vst::ParamValue PLUGIN_API normalizedParamToPlain (
        Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value) SMTG_OVERRIDE;
    Steinberg::Vst::ParamValue PLUGIN_API plainParamToNormalized (
        Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value) SMTG_OVERRIDE;
    Steinberg::Vst::ParamValue PLUGIN_API getParamNormalized (
        Steinberg::Vst::ParamID id) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setParamNormalized (
        Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setComponentHandler (
        Steinberg::Vst::IComponentHandler* handler) SMTG_OVERRIDE;
    Steinberg::IPlugView* PLUGIN_API createView (Steinberg::FIDString name) SMTG_OVERRIDE;

    /** 读取一个参数的普通数值。 */
    float getParameterPlain (int index) const noexcept;
    /** 直接设置普通数值，供 VST3 自动化、状态恢复和内部逻辑使用。 */
    void setParameterPlain (int index, float value) noexcept;

    /** 界面开始拖动或操作参数时通知宿主。 */
    void beginParameterGesture (int index);
    /** 界面修改参数并请求宿主记录自动化。 */
    void setParameterFromEditor (int index, float value);
    /** 界面结束拖动时通知宿主。 */
    void endParameterGesture (int index);

    OBJ_METHODS (SubHarmonicPlugin, Component)
    DEFINE_INTERFACES
        DEF_INTERFACE (Steinberg::Vst::IComponent)
        DEF_INTERFACE (Steinberg::Vst::IAudioProcessor)
        DEF_INTERFACE (Steinberg::Vst::IEditController)
    END_DEFINE_INTERFACES (Component)
    REFCOUNT_METHODS (Component)

private:
    /** 参数 ID 与数组下标相同；原子量允许界面和音频线程并行访问。 */
    std::array<std::atomic<float>, paramCount> parameters {};
    SubHarmonicDsp dsp;
    double currentSampleRate = 48000.0;
    Steinberg::IPtr<Steinberg::Vst::IComponentHandler> componentHandler;

    SubHarmonicPlugin (const SubHarmonicPlugin&) = delete;
    SubHarmonicPlugin& operator= (const SubHarmonicPlugin&) = delete;
};

/** 独立 SUB 插件工厂。 */
class SubHarmonicFactory final : public Steinberg::IPluginFactory
{
public:
    Steinberg::tresult PLUGIN_API queryInterface (
        const Steinberg::TUID iid, void** obj) SMTG_OVERRIDE;
    Steinberg::uint32 PLUGIN_API addRef() SMTG_OVERRIDE { return 1; }
    Steinberg::uint32 PLUGIN_API release() SMTG_OVERRIDE { return 1; }
    Steinberg::tresult PLUGIN_API getFactoryInfo (
        Steinberg::PFactoryInfo* info) SMTG_OVERRIDE;
    Steinberg::int32 PLUGIN_API countClasses() SMTG_OVERRIDE { return 1; }
    Steinberg::tresult PLUGIN_API getClassInfo (
        Steinberg::int32 index, Steinberg::PClassInfo* info) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API createInstance (
        Steinberg::FIDString cid, Steinberg::FIDString iid, void** obj) SMTG_OVERRIDE;
};

extern const Steinberg::TUID subHarmonicClassId;

} // namespace subharmonic
} // namespace minimixer
