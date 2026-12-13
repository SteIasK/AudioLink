#include "PluginEditor.h"

namespace
{
const juce::Colour kBgColor       = juce::Colour::fromRGB(22, 24, 29);
const juce::Colour kCardColor     = juce::Colour::fromRGB(32, 35, 43);
const juce::Colour kAccentColor   = juce::Colour::fromRGB(72, 168, 255);
const juce::Colour kActiveGreen   = juce::Colour::fromRGB(64, 214, 134);
const juce::Colour kRecRed        = juce::Colour::fromRGB(232, 72, 85);
const juce::Colour kTextPrimary   = juce::Colour::fromRGB(238, 241, 246);
const juce::Colour kTextSecondary = juce::Colour::fromRGB(150, 158, 174);

juce::String getModeDescription(audiolink::PluginMode mode)
{
    switch (mode)
    {
        case audiolink::PluginMode::InstrumentLink:
            return "Bitwig track -> Sends MIDI out & receives remote instrument audio back.";
        case audiolink::PluginMode::SendAudio:
            return "Logic Audio FX / source -> Sends this track's audio to Target IP.";
        case audiolink::PluginMode::ReceiveAudio:
            return "Audio track -> Receives audio stream from a remote sender on this Channel.";
        case audiolink::PluginMode::SendAudioMidi:
            return "Hybrid source -> Sends both audio and MIDI from this track to Target IP.";
        case audiolink::PluginMode::ReceiveMidi:
            return "Logic MIDI FX / synth -> Receives remote MIDI to play instruments.";
        default:
            return {};
    }
}
} // namespace

// ==============================================================================
// DraggableExportPad
// ==============================================================================
DraggableExportPad::DraggableExportPad(const juce::String& baseTitle, std::function<juce::File()> exportFn)
    : title(baseTitle), onExport(std::move(exportFn))
{
    setMouseCursor(juce::MouseCursor::NormalCursor);
}

void DraggableExportPad::setStatus(bool hasDataNow, const juce::String& detailText)
{
    if (hasData != hasDataNow || detail != detailText)
    {
        hasData = hasDataNow;
        detail = detailText;
        setMouseCursor(hasData ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor);
        repaint();
    }
}

void DraggableExportPad::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat().reduced(1.0f);
    const auto bg = hasData
        ? (hovered ? kAccentColor.withAlpha(0.28f) : kAccentColor.withAlpha(0.16f))
        : kBgColor.withAlpha(0.75f);
    const auto border = hasData ? kAccentColor : juce::Colour::fromRGB(58, 63, 76);

    g.setColour(bg);
    g.fillRoundedRectangle(bounds, 6.0f);

    g.setColour(border);
    g.drawRoundedRectangle(bounds, 6.0f, hasData ? 1.5f : 1.0f);

    g.setColour(hasData ? kTextPrimary : kTextSecondary.withAlpha(0.6f));
    g.setFont(juce::FontOptions(12.0f, hasData ? juce::Font::bold : juce::Font::plain));

    juce::String label = hasData ? (title + " (" + detail + ")") : (title + " (empty)");
    g.drawFittedText(label, getLocalBounds().reduced(6, 2), juce::Justification::centred, 1);
}

void DraggableExportPad::mouseDrag(const juce::MouseEvent& e)
{
    if (!hasData || dragStarted || !onExport)
        return;

    if (e.getDistanceFromDragStart() >= 4)
    {
        dragStarted = true;
        auto exported = onExport();
        if (exported.existsAsFile())
        {
            juce::DragAndDropContainer::performExternalDragDropOfFiles(
                juce::StringArray { exported.getFullPathName() }, false, this);
        }
    }
}

// ==============================================================================
// AudioLinkEditor
// ==============================================================================
AudioLinkEditor::AudioLinkEditor(AudioLinkProcessor& p)
    : AudioProcessorEditor(&p),
      audioProcessorRef(p),
      dragAudioPad("Drag WAV", [this] { return audioProcessorRef.exportCapturedAudioToTempWav(); }),
      dragMidiPad("Drag MIDI", [this] { return audioProcessorRef.exportCapturedMidiToTempFile(); })
{
    setSize(460, AudioLinkProcessor::isMidiFxBuild() ? 295 : 430);

    // Title & Local IP
    titleLabel.setText(AudioLinkProcessor::isMidiFxBuild() ? "AudioLink MIDI" : "AudioLink", juce::dontSendNotification);
    titleLabel.setFont(juce::FontOptions(20.0f, juce::Font::bold));
    titleLabel.setColour(juce::Label::textColourId, kTextPrimary);
    addAndMakeVisible(titleLabel);

    localIpLabel.setText("This PC IP: " + audioProcessorRef.getLocalLanIp(), juce::dontSendNotification);
    localIpLabel.setFont(juce::FontOptions(12.5f));
    localIpLabel.setColour(juce::Label::textColourId, kTextSecondary);
    localIpLabel.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(localIpLabel);

    statusLabel.setText("Idle", juce::dontSendNotification);
    statusLabel.setFont(juce::FontOptions(12.5f, juce::Font::bold));
    statusLabel.setColour(juce::Label::textColourId, kTextSecondary);
    addAndMakeVisible(statusLabel);

    // Mode
    modeLabel.setText("Mode", juce::dontSendNotification);
    modeLabel.setColour(juce::Label::textColourId, kTextSecondary);
    addAndMakeVisible(modeLabel);

    modeBox.addItem("Instrument Link (Send MIDI + Recv Audio)", 1);
    modeBox.addItem("Send Audio", 2);
    modeBox.addItem("Receive Audio", 3);
    modeBox.addItem("Send Audio + MIDI", 4);
    modeBox.addItem("Receive MIDI", 5);
    addAndMakeVisible(modeBox);

    modeDescLabel.setFont(juce::FontOptions(11.5f));
    modeDescLabel.setColour(juce::Label::textColourId, kAccentColor.withAlpha(0.9f));
    modeDescLabel.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(modeDescLabel);

    if (AudioLinkProcessor::isMidiFxBuild())
    {
        modeBox.setSelectedId(5, juce::dontSendNotification);
        modeBox.setEnabled(false);
    }
    else
    {
        modeAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
            audioProcessorRef.getAPVTS(), "mode", modeBox);
        modeBox.onChange = [this] { updateControlVisibility(); };
    }

    // Channel (1-16)
    channelLabel.setText("Channel", juce::dontSendNotification);
    channelLabel.setColour(juce::Label::textColourId, kTextSecondary);
    addAndMakeVisible(channelLabel);

    for (int ch = 1; ch <= 16; ++ch)
        channelBox.addItem("Channel " + juce::String(ch), ch);
    addAndMakeVisible(channelBox);
    channelAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
        audioProcessorRef.getAPVTS(), "channel", channelBox);

    // Target IP (Editable ComboBox with LAN Auto-Discovery & Auto-Reply)
    targetIpLabel.setText("Target IP", juce::dontSendNotification);
    targetIpLabel.setColour(juce::Label::textColourId, kTextSecondary);
    addAndMakeVisible(targetIpLabel);

    targetIpBox.setEditableText(true);
    targetIpBox.setText(audioProcessorRef.getTargetIp(), juce::dontSendNotification);
    targetIpBox.onChange = [this]
    {
        auto txt = targetIpBox.getText().trim();
        if (txt.startsWithIgnoreCase("Auto"))
        {
            audioProcessorRef.setTargetIp("Auto");
            targetIpBox.setText("Auto", juce::dontSendNotification);
        }
        else
        {
            // Extract IP before any "  (HostName...)" suffix
            auto ipOnly = txt.upToFirstOccurrenceOf(" ", false, false).trim();
            audioProcessorRef.setTargetIp(ipOnly.isEmpty() ? "Auto" : ipOnly);
            if (ipOnly != txt)
                targetIpBox.setText(ipOnly, juce::dontSendNotification);
        }
    };
    addAndMakeVisible(targetIpBox);
    refreshTargetIpList();

    // Buffer ms
    bufferLabel.setText("Jitter Buffer", juce::dontSendNotification);
    bufferLabel.setColour(juce::Label::textColourId, kTextSecondary);
    addAndMakeVisible(bufferLabel);

    bufferSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    bufferSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 58, 22);
    bufferSlider.setTextValueSuffix(" ms");
    addAndMakeVisible(bufferSlider);
    bufferAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
        audioProcessorRef.getAPVTS(), "bufferMs", bufferSlider);

    // Mute Local Output
    muteLocalToggle.setColour(juce::ToggleButton::textColourId, kTextPrimary);
    addAndMakeVisible(muteLocalToggle);
    muteAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
        audioProcessorRef.getAPVTS(), "muteLocal", muteLocalToggle);

    // Port Info
    portInfoLabel.setFont(juce::FontOptions(11.5f));
    portInfoLabel.setColour(juce::Label::textColourId, kTextSecondary);
    addAndMakeVisible(portInfoLabel);

    // Capture & Drag Controls
    autoCaptureToggle.setColour(juce::ToggleButton::textColourId, kTextPrimary);
    autoCaptureToggle.setTooltip("Automatically captures incoming audio/MIDI and trims silence");
    addAndMakeVisible(autoCaptureToggle);
    autoCaptureAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
        audioProcessorRef.getAPVTS(), "autoCapture", autoCaptureToggle);

    captureButton.setClickingTogglesState(false);
    captureButton.onClick = [this]
    {
        audioProcessorRef.setCapturing(!audioProcessorRef.isManualCapturing());
    };
    addAndMakeVisible(captureButton);

    clearCaptureButton.onClick = [this]
    {
        audioProcessorRef.clearCapture();
    };
    addAndMakeVisible(clearCaptureButton);

    if (!AudioLinkProcessor::isMidiFxBuild())
        addAndMakeVisible(dragAudioPad);
    addAndMakeVisible(dragMidiPad);

    updateControlVisibility();
    startTimerHz(20);
}

AudioLinkEditor::~AudioLinkEditor()
{
    stopTimer();
}

void AudioLinkEditor::updateControlVisibility()
{
    const auto mode = audioProcessorRef.getCurrentMode();
    modeDescLabel.setText(getModeDescription(mode), juce::dontSendNotification);

    const bool needsTargetIp = (mode == audiolink::PluginMode::InstrumentLink
                                || mode == audiolink::PluginMode::SendAudio
                                || mode == audiolink::PluginMode::SendAudioMidi);
    const bool needsBuffer   = (!AudioLinkProcessor::isMidiFxBuild())
                               && (mode == audiolink::PluginMode::InstrumentLink
                                   || mode == audiolink::PluginMode::ReceiveAudio);
    const bool needsMute     = (!AudioLinkProcessor::isMidiFxBuild())
                               && (mode == audiolink::PluginMode::SendAudio
                                   || mode == audiolink::PluginMode::SendAudioMidi);

    targetIpLabel.setEnabled(needsTargetIp);
    targetIpBox.setEnabled(needsTargetIp);
    bufferLabel.setEnabled(needsBuffer);
    bufferSlider.setEnabled(needsBuffer);
    muteLocalToggle.setEnabled(needsMute);
}

void AudioLinkEditor::refreshTargetIpList()
{
    if (AudioLinkProcessor::isMidiFxBuild())
        return;

    auto peers = audioProcessorRef.getOnlinePeers();
    juce::String sig;
    for (const auto& peer : peers)
        sig += peer.ip + "|" + peer.hostName + "|" + juce::String(peer.channel) + ";";

    if (sig == lastPeerListSignature && targetIpBox.getNumItems() > 0)
        return;

    lastPeerListSignature = sig;
    const auto currentText = targetIpBox.getText();

    targetIpBox.clear(juce::dontSendNotification);
    targetIpBox.addItem("Auto (Auto-Reply / LAN Discovery)", 1);
    targetIpBox.addItem("127.0.0.1  (Localhost)", 2);

    int nextId = 3;
    juce::StringArray addedIps;
    for (const auto& peer : peers)
    {
        const auto label = peer.ip + "  (" + peer.hostName + " · Ch" + juce::String(peer.channel) + ")";
        if (!addedIps.contains(label))
        {
            targetIpBox.addItem(label, nextId++);
            addedIps.add(label);
        }
    }

    targetIpBox.setText(currentText.isEmpty() ? audioProcessorRef.getTargetIp() : currentText, juce::dontSendNotification);
}

void AudioLinkEditor::timerCallback()
{
    updateControlVisibility();
    refreshTargetIpList();

    const int ch = audioProcessorRef.getCurrentChannel();
    const int midiPort = audiolink::getMidiPortForChannel(ch);
    const int audioPort = audiolink::getAudioPortForChannel(ch);

    juce::String portText = "UDP " + juce::String(midiPort);
    if (!AudioLinkProcessor::isMidiFxBuild())
        portText += "/" + juce::String(audioPort)
                    + "  |  Target: " + audioProcessorRef.getResolvedTargetIp()
                    + "  |  Buf: " + juce::String(audioProcessorRef.getCurrentBufferedMs(), 1) + "ms";
    portInfoLabel.setText(portText, juce::dontSendNotification);

    const bool rxAudio = audioProcessorRef.isAudioReceivingActive();
    const bool rxMidi  = audioProcessorRef.isMidiReceivingActive();
    const bool tx      = audioProcessorRef.isTxActive();

    if (rxAudio && tx)
    {
        statusLabel.setText("LINKED (TX + RX Audio)", juce::dontSendNotification);
        statusLabel.setColour(juce::Label::textColourId, kActiveGreen);
    }
    else if (rxAudio)
    {
        statusLabel.setText("RECEIVING AUDIO", juce::dontSendNotification);
        statusLabel.setColour(juce::Label::textColourId, kActiveGreen);
    }
    else if (rxMidi)
    {
        statusLabel.setText("RECEIVING MIDI", juce::dontSendNotification);
        statusLabel.setColour(juce::Label::textColourId, kActiveGreen);
    }
    else if (tx)
    {
        statusLabel.setText("SENDING", juce::dontSendNotification);
        statusLabel.setColour(juce::Label::textColourId, kAccentColor);
    }
    else
    {
        statusLabel.setText("STANDBY", juce::dontSendNotification);
        statusLabel.setColour(juce::Label::textColourId, kTextSecondary);
    }

    const float targetL = audioProcessorRef.getPeakL();
    const float targetR = audioProcessorRef.getPeakR();
    smoothPeakL = (targetL > smoothPeakL) ? targetL : smoothPeakL * 0.82f;
    smoothPeakR = (targetR > smoothPeakR) ? targetR : smoothPeakR * 0.82f;

    // Update Capture & Drag UI
    const bool isManual = audioProcessorRef.isManualCapturing();
    const bool isAutoNow = audioProcessorRef.isAutoCapturingNow();
    const bool isCap = isManual || isAutoNow;
    const double capSec = audioProcessorRef.getCapturedAudioSeconds();
    const int capMidi = audioProcessorRef.getCapturedMidiCount();

    captureButton.setButtonText(isManual ? "Stop" : (isAutoNow ? "AUTO" : "REC"));
    captureButton.setColour(juce::TextButton::buttonColourId,
                            isCap ? kRecRed : juce::Colour::fromRGB(50, 56, 68));
    captureButton.setColour(juce::TextButton::textColourOffId, kTextPrimary);

    clearCaptureButton.setColour(juce::TextButton::buttonColourId, juce::Colour::fromRGB(42, 46, 56));
    clearCaptureButton.setEnabled(!isCap && (capSec > 0.01 || capMidi > 0));

    dragAudioPad.setStatus(capSec > 0.05, juce::String(capSec, 1) + "s");
    dragMidiPad.setStatus(capMidi > 0, juce::String(capMidi) + " ev");

    repaint();
}

void AudioLinkEditor::paint(juce::Graphics& g)
{
    g.fillAll(kBgColor);

    // Main card background
    auto cardBounds = getLocalBounds().reduced(12).withTrimmedTop(46);
    g.setColour(kCardColor);
    g.fillRoundedRectangle(cardBounds.toFloat(), 8.0f);

    // Status dot
    const bool active = audioProcessorRef.isAudioReceivingActive() || audioProcessorRef.isMidiReceivingActive() || audioProcessorRef.isTxActive();
    g.setColour(active ? kActiveGreen : juce::Colour::fromRGB(85, 92, 108));
    g.fillEllipse(16.0f, 38.0f, 8.0f, 8.0f);

    // Stereo Peak Meter for AudioLink main build
    if (!AudioLinkProcessor::isMidiFxBuild())
    {
        auto meterArea = getLocalBounds().reduced(24).removeFromBottom(24);
        auto barL = meterArea.removeFromTop(9);
        meterArea.removeFromTop(4);
        auto barR = meterArea.removeFromTop(9);

        auto drawMeter = [&](juce::Rectangle<int> area, float level)
        {
            g.setColour(kBgColor);
            g.fillRoundedRectangle(area.toFloat(), 3.0f);

            const float clamped = juce::jlimit(0.0f, 1.0f, level);
            auto fill = area.withWidth(static_cast<int>(static_cast<float>(area.getWidth()) * clamped));
            g.setColour(clamped > 0.92f ? juce::Colours::orangered : kActiveGreen);
            g.fillRoundedRectangle(fill.toFloat(), 3.0f);
        };

        drawMeter(barL, smoothPeakL);
        drawMeter(barR, smoothPeakR);
    }
}

void AudioLinkEditor::resized()
{
    auto area = getLocalBounds().reduced(16);

    // Header
    auto headerTop = area.removeFromTop(24);
    titleLabel.setBounds(headerTop.removeFromLeft(200));
    localIpLabel.setBounds(headerTop);

    auto statusRow = area.removeFromTop(20);
    statusLabel.setBounds(statusRow.withTrimmedLeft(14));

    area.removeFromTop(12);
    auto inner = area.reduced(10);

    auto row = [&](int h = 26, int gap = 8)
    {
        auto r = inner.removeFromTop(h);
        inner.removeFromTop(gap);
        return r;
    };

    // Mode + Description
    {
        auto r = row(26, 2);
        modeLabel.setBounds(r.removeFromLeft(90));
        modeBox.setBounds(r);
    }
    {
        auto r = row(18, 8);
        modeDescLabel.setBounds(r.withTrimmedLeft(90));
    }

    // Channel
    {
        auto r = row();
        channelLabel.setBounds(r.removeFromLeft(90));
        channelBox.setBounds(r);
    }

    if (!AudioLinkProcessor::isMidiFxBuild())
    {
        // Target IP
        {
            auto r = row();
            targetIpLabel.setBounds(r.removeFromLeft(90));
            targetIpBox.setBounds(r);
        }

        // Buffer
        {
            auto r = row();
            bufferLabel.setBounds(r.removeFromLeft(90));
            bufferSlider.setBounds(r);
        }

        // Mute local
        {
            auto r = row(24);
            muteLocalToggle.setBounds(r);
        }
    }
    else
    {
        targetIpLabel.setVisible(false);
        targetIpBox.setVisible(false);
        bufferLabel.setVisible(false);
        bufferSlider.setVisible(false);
        muteLocalToggle.setVisible(false);
    }

    // Port Info
    portInfoLabel.setBounds(row(18, 8));

    // Capture & Drag toolbar
    auto capRow = row(30, 8);
    autoCaptureToggle.setBounds(capRow.removeFromLeft(56));
    capRow.removeFromLeft(4);
    captureButton.setBounds(capRow.removeFromLeft(52));
    capRow.removeFromLeft(6);
    clearCaptureButton.setBounds(capRow.removeFromRight(46));
    capRow.removeFromRight(6);

    if (!AudioLinkProcessor::isMidiFxBuild())
    {
        auto half = capRow.getWidth() / 2;
        dragAudioPad.setBounds(capRow.removeFromLeft(half - 3));
        capRow.removeFromLeft(6);
        dragMidiPad.setBounds(capRow);
    }
    else
    {
        dragMidiPad.setBounds(capRow);
    }
}
