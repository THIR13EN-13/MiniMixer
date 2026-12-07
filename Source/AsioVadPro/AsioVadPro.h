#pragma once

#include <JuceHeader.h>

#include <memory>
#include <vector>

namespace minimixer
{

using AsioVadProAttachmentLease = std::shared_ptr<void>;

AsioVadProAttachmentLease acquireAsioVadProAttachment (juce::String* errorMessage = nullptr);
void shutdownAsioVadProForProcessExit() noexcept;
bool isAsioVadProDriverPresent();

class AsioVadProRouter
{
public:
    struct Endpoint
    {
        juce::String id;
        juce::String name;    // Speakers：WASAPI 渲染端点
        juce::String mixName; // Mix：与 Speakers 配对的录音端点，供输出界面显示
    };

    AsioVadProRouter();
    ~AsioVadProRouter();

    void initialise (juce::AudioProcessorGraph& graph);
    const std::vector<Endpoint>& getEndpoints() const noexcept;
    juce::AudioProcessorGraph::Node::Ptr getInputNode (const juce::String& endpointId) const;
    juce::AudioProcessorGraph::Node::Ptr getOutputNode (const juce::String& endpointId) const;
    bool usesDeviceName (const juce::String& deviceName) const;
    void prepareMainDevice (const juce::String& inputDeviceName, const juce::String& outputDeviceName);
    void finishMainDevice();
    void syncDeviceFormat (juce::AudioIODevice& device);
    void transferFromAudioCallback (int numFrames) noexcept;
    void setEndpointActive (const juce::String& endpointId, bool inputActive, bool outputActive);
    void stopAll();

private:
    struct Impl;
    std::unique_ptr<Impl> impl;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AsioVadProRouter)
};

} // namespace minimixer
