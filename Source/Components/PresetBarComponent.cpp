#include "PresetBarComponent.h"
#include "../LookAndFeel/MixerLookAndFeel.h"

namespace minimixer
{

//==============================================================================
PresetBarComponent::PresetBarComponent()
    : lastPresetDirectory (AppSettings::getInstance().getLastPresetDirectory())
{
    presetNameLabel.setFont (juce::Font (juce::FontOptions (14.0f)).boldened());
    presetNameLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getTextColour());
    presetNameLabel.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (presetNameLabel);

    auto setupButton = [this] (juce::TextButton& button)
    {
        button.setLookAndFeel (&getLookAndFeel());
        button.setColour (juce::TextButton::buttonColourId, MixerLookAndFeel::getElevatedColour());
        button.setColour (juce::TextButton::textColourOffId, MixerLookAndFeel::getTextColour());
        button.addListener (this);
        addAndMakeVisible (button);
    };

    setupButton (saveButton);
    setupButton (loadButton);
    setupButton (deleteButton);
    setupButton (settingsButton);
}

//==============================================================================
void PresetBarComponent::setCurrentPresetName (const juce::String& presetName,
                                               const juce::File& sourceFile)
{
    currentPresetName = presetName;
    currentPresetFile = sourceFile;

    if (sourceFile.existsAsFile())
        lastPresetDirectory = sourceFile.getParentDirectory();

    updatePresetNameLabel();
}

//==============================================================================
void PresetBarComponent::clearCurrentPreset()
{
    setCurrentPresetName ({}, {});
}

//==============================================================================
void PresetBarComponent::updatePresetNameLabel()
{
    if (currentPresetName.isNotEmpty())
    {
        presetNameLabel.setText (currentPresetName, juce::dontSendNotification);
        return;
    }

    presetNameLabel.setText (TRANS("--"), juce::dontSendNotification);
}

//==============================================================================
void PresetBarComponent::paint (juce::Graphics& g)
{
    g.fillAll (MixerLookAndFeel::getSurfaceColour());

    g.setColour (MixerLookAndFeel::getBorderColour());
    g.drawHorizontalLine (getHeight() - 1, 0.0f, static_cast<float> (getWidth()));
}

//==============================================================================
void PresetBarComponent::resized()
{
    auto bounds = getLocalBounds().reduced (4, 4);
    const auto rowHeight = bounds.getHeight() / 3;

    // 第 1 行：当前 preset 名称
    presetNameLabel.setBounds (bounds.removeFromTop (rowHeight));

    // 第 2 行：Save + Load
    auto row2 = bounds.removeFromTop (rowHeight);
    auto buttonWidth = (row2.getWidth() - 4) / 2;
    saveButton.setBounds (row2.removeFromLeft (buttonWidth));
    row2.removeFromLeft (4);
    loadButton.setBounds (row2);

    // 第 3 行：Delete + Settings
    auto row3 = bounds.removeFromTop (rowHeight);
    auto buttonWidth3 = (row3.getWidth() - 4) / 2;
    deleteButton.setBounds (row3.removeFromLeft (buttonWidth3));
    row3.removeFromLeft (4);
    settingsButton.setBounds (row3);
}

//==============================================================================
void PresetBarComponent::saveCurrentPreset()
{
    if (currentPresetFile.existsAsFile())
    {
        listeners.call ([this] (Listener& l) { l.savePresetRequested (currentPresetFile); });
        return;
    }

    launchSavePresetDialog();
}

void PresetBarComponent::savePreset()     { launchSavePresetDialog(); }
void PresetBarComponent::loadPreset()     { launchLoadPresetDialog(); }
void PresetBarComponent::deletePreset()   { buttonClicked (&deleteButton); }
void PresetBarComponent::openSettings()   { buttonClicked (&settingsButton); }

//==============================================================================
void PresetBarComponent::buttonClicked (juce::Button* button)
{
    if (button == &saveButton)
    {
        launchSavePresetDialog();
    }
    else if (button == &loadButton)
    {
        launchLoadPresetDialog();
    }
    else if (button == &deleteButton)
    {
        if (! currentPresetFile.existsAsFile())
        {
            juce::AlertWindow::showMessageBoxAsync (juce::AlertWindow::InfoIcon,
                                                    TRANS ("删除预设"),
                                                    TRANS ("请先保存或加载一个预设。"));
            return;
        }

        juce::AlertWindow::showOkCancelBox (juce::AlertWindow::WarningIcon,
                                            TRANS("删除预设"),
                                            TRANS("确定要删除 \"") + currentPresetName + TRANS("\" 吗？"),
                                            TRANS("删除"), TRANS("取消"), this,
                                            juce::ModalCallbackFunction::create ([this] (int result)
        {
            if (result == 1)
                listeners.call ([this] (Listener& l) { l.deletePresetRequested (currentPresetFile); });
        }));
    }
    else if (button == &settingsButton)
    {
        listeners.call ([] (Listener& l) { l.settingsRequested(); });
    }
}

//==============================================================================
void PresetBarComponent::setConfirmHandler (ConfirmHandler handler)
{
    confirmHandler = std::move (handler);
}

//==============================================================================
juce::File PresetBarComponent::getInitialPresetDirectory() const
{
    if (lastPresetDirectory.isDirectory())
        return lastPresetDirectory;

    auto fallback = AppSettings::getInstance().getPresetsDirectory();
    lastPresetDirectory = fallback;
    return fallback;
}

//==============================================================================
void PresetBarComponent::launchSavePresetDialog()
{
    auto initialDir = getInitialPresetDirectory();

    auto defaultName = currentPresetName.isNotEmpty() ? currentPresetName
                                                       : TRANS ("新预设");

    juce::File initialFile;

    if (currentPresetFile.existsAsFile())
    {
        const auto currentFolder = currentPresetFile.getParentDirectory();

        // 已按「同名文件夹」存放的预设：另存为时在预设根目录下新建文件夹
        const auto baseDir = currentFolder.getFileName() == currentPresetName
                                 ? currentFolder.getParentDirectory()
                                 : currentFolder;
        initialFile = baseDir.getChildFile (defaultName + ".minimixer");
    }
    else
    {
        initialFile = initialDir.getChildFile (defaultName + ".minimixer");
    }

    auto chooser = std::make_shared<juce::FileChooser> (TRANS("保存预设"),
                                                        initialFile,
                                                        "*.minimixer",
                                                        true);

    chooser->launchAsync (juce::FileBrowserComponent::saveMode
                          | juce::FileBrowserComponent::canSelectFiles,
                          [this, chooser] (const juce::FileChooser& fc)
    {
        auto result = fc.getResult();

        if (result == juce::File{})
            return;

        if (! result.hasFileExtension (".minimixer"))
            result = result.withFileExtension (".minimixer");

        // 每个预设使用同名文件夹存放：<父目录>/<预设名>/<预设名>.minimixer
        const auto presetName = result.getFileNameWithoutExtension();
        auto parentDir = result.getParentDirectory();
        auto presetFolder = parentDir.getFileName() == presetName
                                ? parentDir
                                : parentDir.getChildFile (presetName);

        if (presetFolder.createDirectory().failed())
            presetFolder = parentDir;

        const auto presetFile = presetFolder.getChildFile (presetName + ".minimixer");

        auto doSave = [this, chooser, presetFile, presetName, presetFolder]()
        {
            currentPresetName = presetName;
            currentPresetFile = presetFile;
            lastPresetDirectory = presetFolder.getFileName() == presetName
                                      ? presetFolder.getParentDirectory()
                                      : presetFolder;
            AppSettings::getInstance().setLastPresetDirectory (lastPresetDirectory);
            presetNameLabel.setText (currentPresetName, juce::dontSendNotification);
            listeners.call ([&presetFile] (Listener& l) { l.savePresetRequested (presetFile); });
        };

        if (presetFile.existsAsFile())
        {
            const auto title = TRANS ("覆盖预设");
            const auto message = TRANS ("名为 \"") + presetFile.getFileName()
                                     + TRANS ("\" 的预设已存在，是否替换？");

            if (confirmHandler != nullptr)
            {
                confirmHandler (title, message, TRANS ("替换"), doSave);
                return;
            }

            juce::AlertWindow::showOkCancelBox (juce::AlertWindow::WarningIcon,
                                                title, message,
                                                TRANS ("替换"), TRANS ("取消"), this,
                                                juce::ModalCallbackFunction::create ([chooser, doSave] (int res)
            {
                if (res == 1)
                    doSave();
            }));
        }
        else
        {
            doSave();
        }
    });
}

//==============================================================================
void PresetBarComponent::launchLoadPresetDialog()
{
    auto initialDir = getInitialPresetDirectory();

    auto chooser = std::make_shared<juce::FileChooser> (TRANS("加载预设"),
                                                        initialDir,
                                                        "*.minimixer",
                                                        true);

    chooser->launchAsync (juce::FileBrowserComponent::openMode
                          | juce::FileBrowserComponent::canSelectFiles,
                          [this, chooser] (const juce::FileChooser& fc)
    {
        auto result = fc.getResult();

        if (result == juce::File{})
            return;

        currentPresetName = result.getFileNameWithoutExtension();
        currentPresetFile = result;

        const auto presetFolder = result.getParentDirectory();
        lastPresetDirectory = presetFolder.getFileName() == currentPresetName
                                  ? presetFolder.getParentDirectory()
                                  : presetFolder;
        AppSettings::getInstance().setLastPresetDirectory (lastPresetDirectory);

        presetNameLabel.setText (currentPresetName, juce::dontSendNotification);

        listeners.call ([&result] (Listener& l) { l.loadPresetRequested (result); });
    });
}

} // namespace minimixer
