#pragma once

// SpatialMixer 的纯原生 VST3 实现：对外 2 进 2 出，
// 内部把立体声上混到 8 个虚拟音箱，每条通道可串联 VST3 子插件，
// 最后经双耳渲染输出给耳机。

#include "BinauralDecoder.h"
#include "../../MiniMixer/Native/NativeVST3.h"

#include "pluginterfaces/base/fplatform.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "public.sdk/source/vst/vstcomponent.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace minimixer
{
namespace spatial
{

class SpatialMixerView;

/** 一条总线：把两只（或一只）虚拟音箱合并成一条可加插件的轨道。 */
struct BusDefinition
{
    const wchar_t* name;
    const wchar_t* shortName;
    int speakerLeft;
    int speakerRight;   // 单声道总线与 speakerLeft 相同
    bool stereo;
};

inline constexpr int kBusCount = 6;
/** 界面顶部实际显示的全局旋钮数量（输出电平与直达声不再提供旋钮）。 */
inline constexpr int kGlobalKnobCount = 13;

/**
 * 输入 / 输出轨之外的 6 条总线，顺序与编辑器轨道 1..6 一致。
 * 最后一条是次低音：speakerLeft / speakerRight 为 -1，表示它不对应任何虚拟音箱，
 * 信号在双耳解码之后单独生成，因此不参与上混与 HRIR 卷积。
 */
inline const std::array<BusDefinition, kBusCount>& busLayout()
{
    static const std::array<BusDefinition, kBusCount> layout {{
        { L"前置", L"L / R",   0, 1, true },
        { L"中置", L"C",       2, 2, false },
        { L"低频", L"LFE",     3, 3, false },
        { L"侧置", L"Ls / Rs", 4, 5, true },
        { L"后置", L"Lb / Rb", 6, 7, true },
        { L"次低音", L"SUB",  -1, -1, true },
    }};
    return layout;
}

/** 次低音总线的下标（没有对应音箱的那一条）。 */
inline int subharmonicBusIndex() noexcept
{
    for (int index = 0; index < kBusCount; ++index)
        if (busLayout()[static_cast<std::size_t> (index)].speakerLeft < 0)
            return index;
    return -1;
}

class SpatialMixerPlugin final : public Steinberg::Vst::Component,
                                 public Steinberg::Vst::IAudioProcessor,
                                 public Steinberg::Vst::IEditController
{
public:
    /** 虚拟音箱数（双耳渲染器的输入声道数）。 */
    static constexpr int channelCount = kSpeakerCount;
    /** 总线数：8 只音箱两两合并成 5 条轨道，另加 1 条次低音总线。 */
    static constexpr int busCount = kBusCount;
    /** 编辑器轨道数：输入轨 + 6 条总线 + 输出轨。 */
    static constexpr int stripCount = busCount + 2;
    static constexpr int maxSlots = 3;

    struct SlotState
    {
        std::wstring identifier;
        std::wstring name;
        bool bypassed = false;
        std::vector<std::uint8_t> state;
    };

    struct ChannelState
    {
        float gainDb = 0.0f;
        float pan = 0.0f;
        /** 通道内部立体声宽度：0 = 单声道，1 = 原始，2 = 最大展宽。 */
        float stereoWidth = 1.0f;
        /** 双耳渲染强度：0 = 关闭，1 = 默认，2 = 加倍。 */
        float itd = 1.0f;
        float shadow = 1.0f;
        float farLowpass = 1.0f;
        bool muted = false;
        std::array<SlotState, maxSlots> plugins;
    };

    SpatialMixerPlugin();
    ~SpatialMixerPlugin() override;

    Steinberg::tresult PLUGIN_API initialize (Steinberg::FUnknown* context) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API terminate() SMTG_OVERRIDE;

    Steinberg::tresult PLUGIN_API setState (Steinberg::IBStream* state) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getState (Steinberg::IBStream* state) SMTG_OVERRIDE;

    Steinberg::tresult PLUGIN_API setBusArrangements (Steinberg::Vst::SpeakerArrangement* inputs,
                                                      Steinberg::int32 numIns,
                                                      Steinberg::Vst::SpeakerArrangement* outputs,
                                                      Steinberg::int32 numOuts) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getBusArrangement (Steinberg::Vst::BusDirection dir,
                                                     Steinberg::int32 index,
                                                     Steinberg::Vst::SpeakerArrangement& arr) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API canProcessSampleSize (Steinberg::int32 symbolicSampleSize) SMTG_OVERRIDE;
    Steinberg::uint32 PLUGIN_API getLatencySamples() SMTG_OVERRIDE
    {
        return static_cast<Steinberg::uint32> (totalLatency.load());
    }
    Steinberg::tresult PLUGIN_API setupProcessing (Steinberg::Vst::ProcessSetup& setup) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setProcessing (Steinberg::TBool state) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API process (Steinberg::Vst::ProcessData& data) SMTG_OVERRIDE;
    Steinberg::uint32 PLUGIN_API getTailSamples() SMTG_OVERRIDE
    {
        return static_cast<Steinberg::uint32> (totalLatency.load());
    }

    Steinberg::tresult PLUGIN_API setComponentState (Steinberg::IBStream* state) SMTG_OVERRIDE;
    Steinberg::int32 PLUGIN_API getParameterCount() SMTG_OVERRIDE { return 0; }
    Steinberg::tresult PLUGIN_API getParameterInfo (Steinberg::int32,
                                                    Steinberg::Vst::ParameterInfo&) SMTG_OVERRIDE
    {
        return Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API getParamStringByValue (Steinberg::Vst::ParamID,
                                                         Steinberg::Vst::ParamValue,
                                                         Steinberg::Vst::String128) SMTG_OVERRIDE
    {
        return Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API getParamValueByString (Steinberg::Vst::ParamID,
                                                         Steinberg::Vst::TChar*,
                                                         Steinberg::Vst::ParamValue&) SMTG_OVERRIDE
    {
        return Steinberg::kResultFalse;
    }
    Steinberg::Vst::ParamValue PLUGIN_API normalizedParamToPlain (Steinberg::Vst::ParamID,
                                                                  Steinberg::Vst::ParamValue value) SMTG_OVERRIDE
    {
        return value;
    }
    Steinberg::Vst::ParamValue PLUGIN_API plainParamToNormalized (Steinberg::Vst::ParamID,
                                                                  Steinberg::Vst::ParamValue value) SMTG_OVERRIDE
    {
        return value;
    }
    Steinberg::Vst::ParamValue PLUGIN_API getParamNormalized (Steinberg::Vst::ParamID) SMTG_OVERRIDE
    {
        return 0.0;
    }
    Steinberg::tresult PLUGIN_API setParamNormalized (Steinberg::Vst::ParamID,
                                                      Steinberg::Vst::ParamValue) SMTG_OVERRIDE
    {
        return Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API setComponentHandler (Steinberg::Vst::IComponentHandler* handler) SMTG_OVERRIDE;
    Steinberg::IPlugView* PLUGIN_API createView (Steinberg::FIDString name) SMTG_OVERRIDE;

    // ---- 编辑器侧访问接口 ----------------------------------------------------
    /** stripIndex：0 = 输入轨，1..6 = 总线轨，7 = 输出轨。 */
    ChannelState getStripState (int stripIndex, bool includePluginStates = true) const;
    std::uint32_t getRevision() const noexcept { return revision.load(); }
    int getTotalLatencySamples() const noexcept { return totalLatency.load(); }

    void setStripGainDb (int stripIndex, float db);
    void setChannelPan (int channelIndex, float pan);
    void setChannelStereoWidth (int channelIndex, float width);
    /** 同时设置该通道的 ITD / 头影衰减 / 远耳低通强度（0~2）。 */
    void setChannelBinaural (int channelIndex, float itd, float shadow, float farLowpass);
    void setStripMuted (int stripIndex, bool muted);

    /** 输入 / 输出立体声宽度：0 = 单声道，1 = 原始，2 = 最大展宽。 */
    float getInputWidth() const noexcept { return inputWidth.load(); }
    void setInputWidth (float width);
    float getOutputWidth() const noexcept { return outputWidth.load(); }
    void setOutputWidth (float width);

    /** 低频量：缩放 LFE 补偿量，0 = 无，1 = 默认，2 = 加倍。 */
    float getBassGain() const noexcept { return bassGain.load(); }
    void setBassGain (float gain);

    /** 全局可调参数（界面顶部旋钮）。 */
    enum GlobalParameter
    {
        globalCrossover = 0,   // 主声道高通分频点（Hz）
        globalLfeCutoff,       // LFE 低通截止频率（Hz）
        globalSideDelay,       // 侧声道去相关延时（ms）
        globalRearDelay,       // 后声道去相关延时（ms）
        globalFrontGain,       // 上混前置权重
        globalCenterGain,      // 上混中置权重
        globalLfeGain,         // 上混 LFE 权重
        globalSideGain,        // 上混侧声道权重
        globalRearGain,        // 上混后声道权重
        globalOutputLevel,     // 总线输出电平
        globalShelfDb,         // 2.5 kHz 高架增益（dB）
        globalPeakDb,          // 250 Hz 钟形增益（dB）
        globalStereoBass,      // 立体声低频量感（低音总线电平）
        globalDryMix,          // 直达声比例（原始立体声直混量）
        globalSubMix,          // 次谐波混合量（0 = 关闭，1 = 全湿）
        globalParameterCount
    };

    float getGlobalParameter (int index) const noexcept;
    void setGlobalParameter (int index, float value);
    static float globalParameterDefault (int index) noexcept;

    std::wstring setStripSlotPlugin (int stripIndex, int slotIndex, const std::wstring& identifier);
    void setStripSlotBypassed (int stripIndex, int slotIndex, bool bypassed);
    void clearStripSlotPlugin (int stripIndex, int slotIndex);
    Steinberg::IPlugView* createStripSlotEditor (int stripIndex, int slotIndex);

    std::array<float, 2> getStripLevels (int stripIndex) const;
    void setPreChangeCallback (std::function<void()> callback);

    OBJ_METHODS (SpatialMixerPlugin, Component)
    DEFINE_INTERFACES
        DEF_INTERFACE (Steinberg::Vst::IComponent)
        DEF_INTERFACE (Steinberg::Vst::IAudioProcessor)
        DEF_INTERFACE (Steinberg::Vst::IEditController)
    END_DEFINE_INTERFACES (Component)
    REFCOUNT_METHODS (Component)

private:
    struct AlignDelay
    {
        std::vector<float> left;
        std::vector<float> right;
        int writeIndex = 0;

        void resize (int requestedSize)
        {
            if (requestedSize <= 0)
                requestedSize = 1;
            if (static_cast<int> (left.size()) == requestedSize)
                return;
            left.assign (static_cast<std::size_t> (requestedSize), 0.0f);
            right.assign (static_cast<std::size_t> (requestedSize), 0.0f);
            writeIndex = 0;
        }

        void process (const float* inputLeft, const float* inputRight,
                      float* outputLeft, float* outputRight, int numSamples,
                      float gain, int delaySamples, float& peakLeft, float& peakRight)
        {
            const auto size = static_cast<int> (left.size());
            if (size <= 0)
                return;
            delaySamples = std::max (0, std::min (delaySamples, size - 1));
            const auto readBack = size - delaySamples;
            for (int sample = 0; sample < numSamples; ++sample)
            {
                const auto valueLeft = inputLeft[sample] * gain;
                const auto valueRight = inputRight[sample] * gain;
                left[static_cast<std::size_t> (writeIndex)] = valueLeft;
                right[static_cast<std::size_t> (writeIndex)] = valueRight;
                auto readIndex = writeIndex + readBack;
                if (readIndex >= size)
                    readIndex -= size;
                outputLeft[sample] = left[static_cast<std::size_t> (readIndex)];
                outputRight[sample] = right[static_cast<std::size_t> (readIndex)];
                peakLeft = std::max (peakLeft, std::abs (valueLeft));
                peakRight = std::max (peakRight, std::abs (valueRight));
                ++writeIndex;
                if (writeIndex >= size)
                    writeIndex = 0;
            }
        }
    };

    struct ChannelRuntime
    {
        ChannelState model;
        std::array<std::unique_ptr<nativevst3::PluginInstance>, maxSlots> plugins;
        std::array<std::vector<float>, 2> buffer;
        std::array<std::vector<float>, 2> aligned;
        AlignDelay align;
        std::array<std::atomic<float>, 2> levels { 0.0f, 0.0f };
    };

    mutable std::mutex audioMutex;
    /** 6 条总线：前置 / 中置 / 低频 / 侧置 / 后置 / 次低音，各自一条插件链。 */
    std::array<ChannelRuntime, busCount> buses;
    /** 输入轨（上混前）与输出轨（双耳渲染后）的独立插件链。 */
    ChannelRuntime inputStrip;
    ChannelRuntime outputStrip;
    /** 上混权重仍按虚拟音箱计算，总线左右声道各取对应音箱的权重。 */
    std::array<std::array<float, 2>, channelCount> upmixGains {};
    /** 全局参数（分频点、延时、矩阵权重、输出电平、音色）。 */
    std::array<std::atomic<float>, globalParameterCount> globalParameters {};
    std::array<std::vector<float>, 2> chainScratch;
    std::array<std::vector<float>, 2> hostInputCopies;
    /** 直达声延时线：与双耳渲染的 HRIR 前导延迟对齐，避免干湿混合产生梳状抵消。 */
    std::array<std::vector<float>, 2> dryDelayLines;
    std::size_t dryDelayPosition = 0;
    std::array<std::vector<float>, channelCount> upmixDelay;
    std::array<int, channelCount> upmixDelayIndices {};
    std::array<int, channelCount> upmixDelaySamples {};
    /** 稀疏随机脉冲（velvet noise）去相关核：幅度谱平直、相位随机，避免周期性梳状。 */
    struct VelvetTap
    {
        int delay = 0;
        float gain = 0.0f;
    };
    std::array<std::vector<VelvetTap>, channelCount> velvetTaps;
    /** 各声道扩散量（0 = 与直达声完全相干，1 = 完全扩散）。 */
    std::array<float, channelCount> velvetMix {};
    std::array<int, busCount> busChainLatency {};
    BinauralDecoder decoder;
    std::atomic<float> inputWidth { 1.0f };
    std::atomic<float> outputWidth { 1.0f };
    std::atomic<float> bassGain { 1.0f };
    float smoothedInputWidth = 1.0f;
    float smoothedOutputWidth = 1.0f;
    double currentSampleRate = 44100.0;
    int currentBlockSize = 512;
    int chainLatency = 0;
    std::atomic<int> totalLatency { 0 };
    std::atomic<bool> processing { false };
    std::atomic<std::uint32_t> revision { 1 };
    std::function<void()> preChangeCallback;
    Steinberg::IPtr<Steinberg::Vst::IComponentHandler> componentHandler;

    void allocateBuffersLocked();
    void updateLatencyLocked();
    void updateDecoderLocked();
    /** 按全局参数重建上混矩阵权重与去相关延时。 */
    void updateUpmixLocked();
    void rebuildPluginsForConfiguration (double sampleRate, int maximumBlockSize);
    void processChunk (const float* const* inputs, float* const* outputs, Steinberg::int32 numSamples);
    ChannelRuntime* runtimeForStrip (int stripIndex) noexcept;
    const ChannelRuntime* runtimeForStrip (int stripIndex) const noexcept;
    /** 音箱 → 所属总线（0..4）。 */
    static int busForSpeaker (int speakerIndex) noexcept;
    bool isBusStrip (int stripIndex) const noexcept
    {
        return stripIndex >= 1 && stripIndex <= busCount;
    }
    /** 跑一条轨道的插件链 + 推子，结果写入 strip.aligned（并按需拷贝到 output）。 */
    void processStripChain (ChannelRuntime& strip, const float* inputLeft, const float* inputRight,
                            int numSamples, int delaySamples, float* outputLeft, float* outputRight);
    void notifyChanged() noexcept { revision.fetch_add (1); }

    SpatialMixerPlugin (const SpatialMixerPlugin&) = delete;
    SpatialMixerPlugin& operator= (const SpatialMixerPlugin&) = delete;
};

class SpatialMixerFactory final : public Steinberg::IPluginFactory
{
public:
    Steinberg::tresult PLUGIN_API queryInterface (const Steinberg::TUID iid, void** obj) SMTG_OVERRIDE;
    Steinberg::uint32 PLUGIN_API addRef() SMTG_OVERRIDE { return 1; }
    Steinberg::uint32 PLUGIN_API release() SMTG_OVERRIDE { return 1; }
    Steinberg::tresult PLUGIN_API getFactoryInfo (Steinberg::PFactoryInfo* info) SMTG_OVERRIDE;
    Steinberg::int32 PLUGIN_API countClasses() SMTG_OVERRIDE { return 1; }
    Steinberg::tresult PLUGIN_API getClassInfo (Steinberg::int32 index, Steinberg::PClassInfo* info) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API createInstance (Steinberg::FIDString cid,
                                                  Steinberg::FIDString iid,
                                                  void** obj) SMTG_OVERRIDE;
};

extern const Steinberg::TUID spatialMixerClassId;

} // namespace spatial
} // namespace minimixer
