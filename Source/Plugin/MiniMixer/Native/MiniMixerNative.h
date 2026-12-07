#pragma once

// MiniMixer 的纯原生 VST3 实现：VST3 SDK + Win32，不依赖 JUCE。

#include "NativeVST3.h"

#include "pluginterfaces/base/fplatform.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/vstspeaker.h"
#include "public.sdk/source/vst/vstcomponent.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace minimixer
{
namespace mm
{

class MiniMixerView;

class MiniMixerPlugin final : public Steinberg::Vst::Component,
                              public Steinberg::Vst::IAudioProcessor,
                              public Steinberg::Vst::IEditController
{
public:
    static constexpr int maxTracks = 16;
    static constexpr int maxSlots = 6;

    struct InnerPluginState
    {
        std::wstring identifier;
        std::wstring name;
        bool bypassed = false;
        std::vector<std::uint8_t> state;
    };

    struct TrackState
    {
        std::wstring name;
        int inputTrack = -1;
        float gainDb = 0.0f;
        float pan = 0.0f;
        bool muted = false;
        std::array<InnerPluginState, maxSlots> plugins;
    };

    MiniMixerPlugin();
    ~MiniMixerPlugin() override;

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
    Steinberg::uint32 PLUGIN_API getLatencySamples() SMTG_OVERRIDE { return 0; }
    Steinberg::tresult PLUGIN_API setupProcessing (Steinberg::Vst::ProcessSetup& setup) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setProcessing (Steinberg::TBool state) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API process (Steinberg::Vst::ProcessData& data) SMTG_OVERRIDE;
    Steinberg::uint32 PLUGIN_API getTailSamples() SMTG_OVERRIDE { return 0; }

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

    int getNumTracks() const;
    TrackState getTrackState (int trackIndex, bool includePluginStates = true) const;
    std::uint32_t getRevision() const noexcept { return revision.load(); }

    void setTrackName (int trackIndex, const std::wstring& name);
    void setTrackInput (int trackIndex, int inputTrack);
    void setTrackGainDb (int trackIndex, float db);
    void setTrackPan (int trackIndex, float pan);
    void setTrackMuted (int trackIndex, bool muted);

    int addTrack();
    void removeTrack (int trackIndex);
    bool wouldCreateFeedback (int trackIndex, int inputTrack) const;

    std::wstring setSlotPlugin (int trackIndex, int slotIndex, const std::wstring& identifier);
    void setSlotBypassed (int trackIndex, int slotIndex, bool bypassed);
    void clearSlotPlugin (int trackIndex, int slotIndex);
    Steinberg::IPlugView* createSlotEditor (int trackIndex, int slotIndex);

    std::array<float, 2> getTrackLevels (int trackIndex) const;
    void setPreChangeCallback (std::function<void()> callback);

    OBJ_METHODS (MiniMixerPlugin, Component)
    DEFINE_INTERFACES
        DEF_INTERFACE (Steinberg::Vst::IComponent)
        DEF_INTERFACE (Steinberg::Vst::IAudioProcessor)
        DEF_INTERFACE (Steinberg::Vst::IEditController)
    END_DEFINE_INTERFACES (Component)
    REFCOUNT_METHODS (Component)

private:
    struct TrackRuntime
    {
        TrackState model;
        std::array<std::unique_ptr<nativevst3::PluginInstance>, maxSlots> plugins;
        std::array<std::vector<float>, 2> buffer;
        std::array<std::vector<float>, 2> scratch;
        std::array<std::atomic<float>, 2> levels { 0.0f, 0.0f };

        TrackRuntime() = default;
        TrackRuntime (TrackRuntime&& other) noexcept
            : model (std::move (other.model)), plugins (std::move (other.plugins)),
              buffer (std::move (other.buffer)), scratch (std::move (other.scratch))
        {
            levels[0].store (other.levels[0].load());
            levels[1].store (other.levels[1].load());
        }
        TrackRuntime& operator= (TrackRuntime&& other) noexcept
        {
            model = std::move (other.model);
            plugins = std::move (other.plugins);
            buffer = std::move (other.buffer);
            scratch = std::move (other.scratch);
            levels[0].store (other.levels[0].load());
            levels[1].store (other.levels[1].load());
            return *this;
        }
        TrackRuntime (const TrackRuntime&) = delete;
        TrackRuntime& operator= (const TrackRuntime&) = delete;
    };

    mutable std::mutex audioMutex;
    std::vector<TrackRuntime> tracks;
    std::array<std::vector<float>, 2> hostInputCopies;
    std::vector<int> processingOrder;
    double currentSampleRate = 44100.0;
    int currentBlockSize = 512;
    std::atomic<bool> processing { false };
    std::atomic<std::uint32_t> revision { 1 };
    std::function<void()> preChangeCallback;
    Steinberg::IPtr<Steinberg::Vst::IComponentHandler> componentHandler;

    TrackRuntime makeTrack (int index) const;
    void allocateBuffersLocked();
    void rebuildRoutingLocked();
    void rebuildPluginsForConfiguration (double sampleRate, int maximumBlockSize);
    void processChunk (const float* const* inputs, float* const* outputs, Steinberg::int32 numSamples);
    void notifyChanged() noexcept { revision.fetch_add (1); }

    MiniMixerPlugin (const MiniMixerPlugin&) = delete;
    MiniMixerPlugin& operator= (const MiniMixerPlugin&) = delete;
};

class MiniMixerFactory final : public Steinberg::IPluginFactory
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

extern const Steinberg::TUID miniMixerClassId;

} // namespace mm
} // namespace minimixer
