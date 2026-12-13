#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "PluginProcessor.h"
#include <functional>

class DraggableExportPad : public juce::Component
{
public:
    DraggableExportPad(const juce::String& baseTitle, std::function<juce::File()> exportFn);

    void setStatus(bool hasDataNow, const juce::String& detailText);
    void paint(juce::Graphics& g) override;
    void mouseEnter(const juce::MouseEvent&) override { hovered = true; repaint(); }
    void mouseExit(const juce::MouseEvent&) override  { hovered = false; repaint(); }
    void mouseDown(const juce::MouseEvent&) override  { dragStarted = false; }
    void mouseDrag(const juce::MouseEvent& e) override;

private:
    juce::String title;
    juce::String detail;
    std::function<juce::File()> onExport;
    bool hasData = false;
    bool hovered = false;
    bool dragStarted = false;
};

class AudioLinkEditor : public juce::AudioProcessorEditor,
                        private juce::Timer
{
public:
    explicit AudioLinkEditor(AudioLinkProcessor&);
    ~AudioLinkEditor() override;

    void paint(juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;
    void updateControlVisibility();
    void refreshTargetIpList();

    AudioLinkProcessor& audioProcessorRef;

    juce::Label titleLabel;
    juce::Label localIpLabel;
    juce::Label statusLabel;

    juce::Label modeLabel;
    juce::ComboBox modeBox;
    juce::Label modeDescLabel;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> modeAttachment;

    juce::Label channelLabel;
    juce::ComboBox channelBox;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> channelAttachment;

    juce::Label targetIpLabel;
    juce::ComboBox targetIpBox;
    juce::String lastPeerListSignature;

    juce::Label bufferLabel;
    juce::Slider bufferSlider;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> bufferAttachment;

    juce::ToggleButton muteLocalToggle { "Mute Local Output (when sending audio)" };
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> muteAttachment;

    juce::Label portInfoLabel;

    // Capture & Drag-and-Drop controls
    juce::ToggleButton autoCaptureToggle { "Auto" };
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> autoCaptureAttachment;
    juce::TextButton captureButton { "REC" };
    juce::TextButton clearCaptureButton { "Clear" };
    DraggableExportPad dragAudioPad;
    DraggableExportPad dragMidiPad;

    float smoothPeakL = 0.0f;
    float smoothPeakR = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AudioLinkEditor)
};
