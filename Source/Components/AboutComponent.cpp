#include "AboutComponent.h"
#include "../LookAndFeel/MixerLookAndFeel.h"

namespace minimixer
{

//==============================================================================
AboutComponent::AboutComponent()
{
    titleLabel.setText (TRANS("MiniMixer"), juce::dontSendNotification);
    titleLabel.setFont (juce::Font (juce::FontOptions (24.0f)).boldened());
    titleLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getAccentColour());
    titleLabel.setJustificationType (juce::Justification::centred);
    addAndMakeVisible (titleLabel);

    juce::String verStr;
   #if defined(MINIMIXER_VERSION_MAJOR) && defined(MINIMIXER_VERSION_MINOR) && defined(MINIMIXER_VERSION_PATCH)
    verStr = juce::String (MINIMIXER_VERSION_MAJOR) + "."
           + juce::String (MINIMIXER_VERSION_MINOR) + "."
           + juce::String (MINIMIXER_VERSION_PATCH);
   #else
    verStr = juce::String (ProjectInfo::versionString);
   #endif
   #ifdef NDEBUG
    verStr += " Release";
   #else
    verStr += " Debug";
   #endif
    versionLabel.setText (TRANS ("Version") + " " + verStr,
                      juce::dontSendNotification);
    versionLabel.setFont (juce::Font (juce::FontOptions (14.0f)));
    versionLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getMutedTextColour());
    versionLabel.setJustificationType (juce::Justification::centred);
    addAndMakeVisible (versionLabel);

    noticeEditor.setMultiLine (true);
    noticeEditor.setReadOnly (true);
    noticeEditor.setCaretVisible (false);
    noticeEditor.setFont (juce::Font (juce::FontOptions (12.0f)));
    noticeEditor.setColour (juce::TextEditor::backgroundColourId, MixerLookAndFeel::getSurfaceColour());
    noticeEditor.setColour (juce::TextEditor::textColourId, MixerLookAndFeel::getTextColour());
    noticeEditor.setColour (juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
    noticeEditor.setColour (juce::TextEditor::focusedOutlineColourId, juce::Colours::transparentBlack);

    noticeEditor.setText (
        TRANS("Thank you for the open source project GitHub: github.com/XmengMD/Minixer\n\n")
        + TRANS("License\n")
        + TRANS("-------\n")
        + TRANS("MiniMixer is licensed under the GNU Affero General Public License v3.0 (AGPLv3).\n")
        + TRANS("Source code is available at the GitHub repository above.\n\n")
        + TRANS("Third-party notices\n")
        + TRANS("-------------------\n")
        + TRANS("JUCE framework: Copyright Raw Material Software Limited. "
                "Dual-licensed under AGPLv3 and the JUCE commercial license.\n\n")
        + TRANS("ASIO: ASIO is a trademark and software of Steinberg Media Technologies GmbH. "
                "This application uses the Steinberg ASIO SDK under the terms of the "
                "Steinberg ASIO License Agreement. Redistribution of the ASIO SDK is prohibited.\n\n")
        + TRANS("VST3: VST is a trademark of Steinberg Media Technologies GmbH. "
                "This application uses the Steinberg VST3 SDK under the terms of the "
                "Steinberg VST3 License or the GPLv3.\n\n")
        + TRANS("This software is provided \"as is\", without warranty of any kind.\n"));
    addAndMakeVisible (noticeEditor);

    closeButton.setLookAndFeel (&getLookAndFeel());
    closeButton.setColour (juce::TextButton::buttonColourId, MixerLookAndFeel::getSurfaceColour());
    closeButton.setColour (juce::TextButton::textColourOffId, MixerLookAndFeel::getTextColour());
    closeButton.onClick = [this]
    {
        if (onClose != nullptr)
            onClose();
    };
    addAndMakeVisible (closeButton);
}

//==============================================================================
void AboutComponent::setCloseButtonVisible (bool shouldBeVisible)
{
    closeButton.setVisible (shouldBeVisible);
    resized();
}

//==============================================================================
void AboutComponent::resized()
{
    auto bounds = getLocalBounds().reduced (20, 20);

    titleLabel.setBounds (bounds.removeFromTop (34));
    bounds.removeFromTop (4);
    versionLabel.setBounds (bounds.removeFromTop (18));
    bounds.removeFromTop (12);

    if (closeButton.isVisible())
    {
        closeButton.setBounds (bounds.removeFromBottom (30).withSizeKeepingCentre (100, 30));
        bounds.removeFromBottom (12);
    }

    noticeEditor.setBounds (bounds);
}

} // namespace minimixer
