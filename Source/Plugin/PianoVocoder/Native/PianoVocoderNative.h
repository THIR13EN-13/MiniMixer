#pragma once

// PianoVocoder —— 最纯粹的"会说话的钢琴"：
//   输入声音 -> 128 个对应 MIDI 琴键频率的带通切片
//            -> 每个切片的短时音量（RMS 标量）作为对应纯正弦键的音量
//            -> 128 个无泛音正弦键按各自音量发声求和。
//   注意：不能用切片原始波形与正弦逐样本相乘——那会产生 f 的高八度 (2f) 泛音。
// 可调参数只有三个：Level（输出电平）、Slice Width（切片宽度/半音）、
// Response（音量包络跟随时间/ms）。
// 除此之外没有任何其他算法：无预加重、无动态均衡、无触发/延音逻辑、
// 无噪声支路、无音高检测、无 FFT、无 lookahead，延迟为 0。
// 原生 VST3 SDK 单组件实现，不依赖 JUCE，自带 Win32/GDI+ 面板。

#include "pluginterfaces/base/fplatform.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/vstspeaker.h"
#include "public.sdk/source/vst/vstcomponent.h"

#include <atomic>
#include <cstdint>

namespace minimixer
{
namespace pv
{

//==============================================================================
class PianoVocoderPlugin final : public Steinberg::Vst::Component,
                                 public Steinberg::Vst::IAudioProcessor,
                                 public Steinberg::Vst::IEditController
{
public:
    PianoVocoderPlugin();
    ~PianoVocoderPlugin() override;

    //--- IPluginBase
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
    Steinberg::int32   PLUGIN_API getParameterCount () SMTG_OVERRIDE { return kParamCount; }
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

    //--- 自定义面板使用的只读/手势接口 ---
    // 读取某个琴键当前的 RMS 音量（供 UI 亮键，音频线程写、UI 线程读，允许米级竞争）
    float getKeyMeter (int key) const noexcept;

    // 面板拖动时把编辑手势同步给宿主（自动化录制/通用面板联动）
    void beginParamGesture (Steinberg::Vst::ParamID id);
    void setParamFromUI (Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue valueNormalized);
    void endParamGesture (Steinberg::Vst::ParamID id);

    //--- VST3 接口表
    OBJ_METHODS (PianoVocoderPlugin, Component)
    DEFINE_INTERFACES
        DEF_INTERFACE (Steinberg::Vst::IComponent)
        DEF_INTERFACE (Steinberg::Vst::IAudioProcessor)
        DEF_INTERFACE (Steinberg::Vst::IEditController)
    END_DEFINE_INTERFACES (Component)
    REFCOUNT_METHODS (Component)

    static constexpr Steinberg::Vst::ParamID kParamLevel    = 0;
    static constexpr Steinberg::Vst::ParamID kParamWidth    = 1;
    static constexpr Steinberg::Vst::ParamID kParamResponse = 2;
    static constexpr Steinberg::int32 kParamCount           = 3;

private:
    std::atomic<float> levelDb { 0.0f };          // 参数 0：输出音量 dB
    std::atomic<float> widthSemitones { 1.0f };   // 参数 1：切片宽度（半音）
    std::atomic<float> responseMs { 10.0f };       // 参数 2：RMS 音量窗口（ms）

    static constexpr int kKeys       = 128;
    static constexpr int kTableSize  = 4096;

    // 128 个切片带通（double 保证 8Hz 最低键在 44.1/48k 下系数稳定）
    double keyFreq[kKeys] {};
    double cfB0[kKeys] {};
    double cfB2[kKeys] {};
    double cfA1[kKeys] {};
    double cfA2[kKeys] {};
    double bpZ1[kKeys] {};
    double bpZ2[kKeys] {};

    // 每个切片的均方能量（用于求 RMS 音量标量）；keyPhase 为正弦键相位
    double keyPower[kKeys] {};
    double keyPhase[kKeys] {};

    // 当前滤波器系数实际使用的宽度（用于检测参数变化后只重算系数、不清状态）
    double activeWidthSemitones = -1.0;

    static float pianoTable[kTableSize];
    static bool  pianoTableReady;

    double sampleRate = 48000.0;
    Steinberg::Vst::SpeakerArrangement activeInArr = Steinberg::Vst::SpeakerArr::kStereo;
    Steinberg::Vst::SpeakerArrangement activeOutArr = Steinberg::Vst::SpeakerArr::kStereo;

    float smoothLevelGain = 1.0f;

    void rebuildSlices() noexcept;
    void updateSliceCoefficients() noexcept;
    void resetDsp() noexcept;
    static void ensurePianoTable() noexcept;

    Steinberg::Vst::IComponentHandler* componentHandler = nullptr;

    PianoVocoderPlugin (const PianoVocoderPlugin&) = delete;
    PianoVocoderPlugin& operator= (const PianoVocoderPlugin&) = delete;
};

//==============================================================================
class PianoVocoderFactory final : public Steinberg::IPluginFactory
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

extern const Steinberg::TUID pianoVocoderClassId;

} // namespace pv
} // namespace minimixer
