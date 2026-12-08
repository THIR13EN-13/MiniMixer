#pragma once

#include "pluginterfaces/base/fplatform.h"
#include "pluginterfaces/vst/vsttypes.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Steinberg
{
class IPlugView;
}

namespace minimixer
{
namespace nativevst3
{

struct PluginDescription
{
    std::wstring filePath;
    std::wstring name;
    std::wstring vendor;
    std::array<std::uint8_t, 16> classId {};

    std::wstring identifier() const;
};

std::vector<std::wstring> getDefaultScanDirectories();
std::vector<PluginDescription> scanPlugins (const std::vector<std::wstring>& directories,
                                            const std::atomic<bool>* cancelled = nullptr);

class PluginInstance
{
public:
    static std::unique_ptr<PluginInstance> create (const PluginDescription& description,
                                                   double sampleRate, int maximumBlockSize,
                                                   std::wstring& error);
    static std::unique_ptr<PluginInstance> create (const std::wstring& identifier,
                                                   double sampleRate, int maximumBlockSize,
                                                   std::wstring& error);
    ~PluginInstance();

    const PluginDescription& description() const;
    bool process (const float* const* inputs, float* const* outputs, Steinberg::int32 numSamples);
    /** 带侧链输入的版本：sidechainInputs 为 2 通道，插件没有侧链总线时忽略。 */
    bool process (const float* const* inputs, const float* const* sidechainInputs,
                  float* const* outputs, Steinberg::int32 numSamples);
    /** 插件是否提供可用的侧链（辅助）输入总线。 */
    bool hasSidechainBus() const;
    int parameterCount() const;
    /** 插件上报的处理延迟（采样）。 */
    int latencySamples() const;
    bool setParameter (Steinberg::Vst::ParamID parameterId, double normalizedValue);
    std::vector<std::uint8_t> getState();
    bool setState (const std::vector<std::uint8_t>& state);
    Steinberg::IPlugView* createEditor();

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    explicit PluginInstance (std::unique_ptr<Impl> implementation);

    PluginInstance (const PluginInstance&) = delete;
    PluginInstance& operator= (const PluginInstance&) = delete;
};

} // namespace nativevst3
} // namespace minimixer
