#pragma once

#include <JuceHeader.h>
#include <optional>
#include <vector>

namespace minimixer
{

struct StudioOneEffect
{
    juce::String name;
    juce::String classId;
    bool isVst3 = false;

    // 已转换为 JUCE VST3PluginState，可直接交给 AudioProcessor::setStateInformation()。
    juce::MemoryBlock pluginState;
};

struct StudioOneChannel
{
    juce::String name;
    bool isBus = false;
    std::vector<StudioOneEffect> effects;
};

struct StudioOneSong
{
    std::vector<StudioOneChannel> channels;
    juce::StringArray warnings;
    int builtInEffectCount = 0;
};

/** 从 Studio One .song ZIP 容器中读取各通道的插入效果及 VST3 预设状态。 */
bool loadStudioOneSong (const juce::File& songFile, StudioOneSong& result,
                        juce::String& errorMessage);

/** 计算 JUCE 为 VST3 PluginDescription::uniqueId 使用的规范化类 ID 哈希。 */
std::optional<int> getStudioOneVst3UniqueId (const juce::String& classId);

} // namespace minimixer
