#include "PluginProcessor.h"
#include "PluginEditor.h"

namespace
{
juce::String detectBestLocalIp()
{
    auto addresses = juce::IPAddress::getAllAddresses(false);
    for (const auto& addr : addresses)
    {
        auto s = addr.toString();
        if (s.startsWith("192.168.") || s.startsWith("10.") || s.startsWith("172."))
            return s;
    }
    return "127.0.0.1";
}
} // namespace

// ==============================================================================
// AudioLinkProcessor
// ==============================================================================
AudioLinkProcessor::AudioLinkProcessor()
#if AUDIOLINK_MIDI_FX_ONLY
    : AudioProcessor(BusesProperties()),
#else
    : AudioProcessor(BusesProperties()
                     .withInput("Input", juce::AudioChannelSet::stereo(), true)
                     .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
#endif
      apvts(*this, nullptr, "PARAMETERS", createParameterLayout())
{
    instanceId = static_cast<uint32_t>(juce::Random::getSystemRandom().nextInt());
    cachedLocalIp = detectBestLocalIp();
    txInterleavedScratch.resize(4096 * 2, 0.0f);
    captureInterleavedScratch.resize(4096 * 2, 0.0f);

    senderThread = std::make_unique<NetworkSenderThread>(*this);
    receiverThread = std::make_unique<NetworkReceiverThread>(*this);

    senderThread->startThread(juce::Thread::Priority::high);
    receiverThread->startThread(juce::Thread::Priority::high);
}

AudioLinkProcessor::~AudioLinkProcessor()
{
    if (senderThread)
    {
        senderThread->signalThreadShouldExit();
        senderThread->wakeUp();
        senderThread->stopThread(500);
    }
    if (receiverThread)
    {
        receiverThread->signalThreadShouldExit();
        receiverThread->stopThread(500);
    }
}

juce::AudioProcessorValueTreeState::ParameterLayout AudioLinkProcessor::createParameterLayout()
{
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> params;

#if AUDIOLINK_MIDI_FX_ONLY
    const int defaultMode = static_cast<int>(audiolink::PluginMode::ReceiveMidi);
#else
    const int defaultMode = static_cast<int>(audiolink::PluginMode::InstrumentLink);
#endif

    params.push_back(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID("mode", 1),
        "Mode",
        juce::StringArray {
            "Instrument Link (Send MIDI + Recv Audio)",
            "Send Audio",
            "Receive Audio",
            "Send Audio + MIDI",
            "Receive MIDI"
        },
        defaultMode));

    params.push_back(std::make_unique<juce::AudioParameterInt>(
        juce::ParameterID("channel", 1),
        "Channel",
        1, 16, 1));

    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("bufferMs", 1),
        "Buffer (ms)",
        juce::NormalisableRange<float>(2.0f, 150.0f, 1.0f),
        20.0f));

    params.push_back(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID("muteLocal", 1),
        "Mute Local Output When Sending",
        false));

    params.push_back(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID("autoCapture", 1),
        "Auto Capture on Signal",
        true));

    return { params.begin(), params.end() };
}

void AudioLinkProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    currentSampleRate.store(sampleRate > 0.0 ? sampleRate : 48000.0, std::memory_order_relaxed);
    rxAudioRing.reset();
    txAudioRing.reset();
    rxMidiRing.reset();
    txMidiRing.reset();

    if (static_cast<size_t>(samplesPerBlock * 2) > txInterleavedScratch.size())
    {
        txInterleavedScratch.resize(static_cast<size_t>(samplesPerBlock * 2), 0.0f);
        captureInterleavedScratch.resize(static_cast<size_t>(samplesPerBlock * 2), 0.0f);
    }
}

void AudioLinkProcessor::releaseResources()
{
}

bool AudioLinkProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
#if AUDIOLINK_MIDI_FX_ONLY
    juce::ignoreUnused(layouts);
    return true;
#else
    if (layouts.getMainOutputChannelSet() != juce::AudioChannelSet::mono()
        && layouts.getMainOutputChannelSet() != juce::AudioChannelSet::stereo())
        return false;

    if (!layouts.getMainInputChannelSet().isDisabled()
        && layouts.getMainInputChannelSet() != layouts.getMainOutputChannelSet())
        return false;

    return true;
#endif
}

audiolink::PluginMode AudioLinkProcessor::getCurrentMode() const
{
#if AUDIOLINK_MIDI_FX_ONLY
    return audiolink::PluginMode::ReceiveMidi;
#else
    auto* p = apvts.getRawParameterValue("mode");
    return static_cast<audiolink::PluginMode>(p ? static_cast<int>(p->load()) : 0);
#endif
}

int AudioLinkProcessor::getCurrentChannel() const
{
    auto* p = apvts.getRawParameterValue("channel");
    return p ? juce::jlimit(1, 16, static_cast<int>(p->load())) : 1;
}

float AudioLinkProcessor::getBufferMs() const
{
    auto* p = apvts.getRawParameterValue("bufferMs");
    return p ? p->load() : 8.0f;
}

bool AudioLinkProcessor::getMuteLocalOnSend() const
{
    auto* p = apvts.getRawParameterValue("muteLocal");
    return p ? (p->load() > 0.5f) : false;
}

bool AudioLinkProcessor::getAutoCaptureEnabled() const
{
    auto* p = apvts.getRawParameterValue("autoCapture");
    return p ? (p->load() > 0.5f) : true;
}

juce::String AudioLinkProcessor::getTargetIp() const
{
    const juce::ScopedLock sl(ipLock);
    return targetIp;
}

juce::String AudioLinkProcessor::getResolvedTargetIp() const
{
    const auto configured = getTargetIp();
    if (configured.equalsIgnoreCase("Auto") || configured.isEmpty())
        return discovery->resolveAutoTargetIp(getCurrentChannel(), getCurrentMode(), instanceId);
    return configured;
}

void AudioLinkProcessor::setTargetIp(const juce::String& newIp)
{
    const juce::ScopedLock sl(ipLock);
    const auto trimmed = newIp.trim();
    targetIp = trimmed.isEmpty() ? "Auto" : trimmed;
}

std::vector<audiolink::DiscoveredPeer> AudioLinkProcessor::getOnlinePeers() const
{
    return discovery->getOnlinePeers(instanceId);
}

bool AudioLinkProcessor::isAudioReceivingActive() const
{
    const auto now = juce::Time::getMillisecondCounterHiRes();
    return (now - static_cast<double>(lastRxAudioMs.load(std::memory_order_relaxed))) < 500.0;
}

bool AudioLinkProcessor::isMidiReceivingActive() const
{
    const auto now = juce::Time::getMillisecondCounterHiRes();
    return (now - static_cast<double>(lastRxMidiMs.load(std::memory_order_relaxed))) < 1200.0;
}

bool AudioLinkProcessor::isTxActive() const
{
    const auto now = juce::Time::getMillisecondCounterHiRes();
    return (now - static_cast<double>(lastTxMs.load(std::memory_order_relaxed))) < 500.0;
}

float AudioLinkProcessor::getCurrentBufferedMs() const
{
    const double sr = currentSampleRate.load(std::memory_order_relaxed);
    if (sr <= 0.0)
        return 0.0f;
    return static_cast<float>(rxAudioRing.getNumReady() * 1000.0 / sr);
}

void AudioLinkProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages)
{
    juce::ScopedNoDenormals noDenormals;

    const auto mode = getCurrentMode();
    const bool wantsSendMidi  = (mode == audiolink::PluginMode::InstrumentLink || mode == audiolink::PluginMode::SendAudioMidi);
    const bool wantsRecvMidi  = (mode == audiolink::PluginMode::ReceiveMidi);

    bool wokeSender = false;

    // 1. Send MIDI (enqueue into lock-free ring)
    if (wantsSendMidi && !midiMessages.isEmpty())
    {
        for (const auto metadata : midiMessages)
        {
            const auto msg = metadata.getMessage();
            if (msg.getRawDataSize() > 0 && msg.getRawDataSize() <= audiolink::kMaxMidiBytes)
            {
                txMidiRing.push(msg.getRawData(), msg.getRawDataSize());
                wokeSender = true;
            }
        }
    }

    // 2. Receive MIDI (inject into host MidiBuffer)
    if (wantsRecvMidi)
    {
        audiolink::MidiEventItem item;
        while (rxMidiRing.pop(item))
        {
            midiMessages.addEvent(item.data, item.length, 0);
        }
    }

    const int numSamples = buffer.getNumSamples();
    float blockPeak = 0.0f;
    bool capturedAudioPrepared = false;

#if !AUDIOLINK_MIDI_FX_ONLY
    const bool wantsSendAudio = (mode == audiolink::PluginMode::SendAudio || mode == audiolink::PluginMode::SendAudioMidi);
    const bool wantsRecvAudio = (mode == audiolink::PluginMode::InstrumentLink || mode == audiolink::PluginMode::ReceiveAudio);
    const int numChannels = buffer.getNumChannels();

    // 3. Send Audio
    if (wantsSendAudio && numSamples > 0 && numChannels > 0)
    {
        const auto* chL = buffer.getReadPointer(0);
        const auto* chR = (numChannels > 1) ? buffer.getReadPointer(1) : chL;

        const int framesToCopy = juce::jmin(numSamples, static_cast<int>(txInterleavedScratch.size() / 2));
        for (int i = 0; i < framesToCopy; ++i)
        {
            txInterleavedScratch[static_cast<size_t>(i * 2)]     = chL[i];
            txInterleavedScratch[static_cast<size_t>(i * 2 + 1)] = chR[i];
        }
        txAudioRing.pushInterleaved(txInterleavedScratch.data(), framesToCopy, 2);
        wokeSender = true;

        std::memcpy(captureInterleavedScratch.data(), txInterleavedScratch.data(), static_cast<size_t>(framesToCopy * 2) * sizeof(float));
        capturedAudioPrepared = true;

        const float pL = buffer.getMagnitude(0, 0, numSamples);
        const float pR = numChannels > 1 ? buffer.getMagnitude(1, 0, numSamples) : pL;
        peakL.store(pL, std::memory_order_relaxed);
        peakR.store(pR, std::memory_order_relaxed);
        blockPeak = juce::jmax(pL, pR);

        if (getMuteLocalOnSend())
            buffer.clear();
    }
    // 4. Receive Audio
    else if (wantsRecvAudio && numSamples > 0 && numChannels > 0)
    {
        const double sr = currentSampleRate.load(std::memory_order_relaxed);
        const int targetJitterFrames = static_cast<int>(sr * (static_cast<double>(getBufferMs()) / 1000.0));
        rxAudioRing.popToBuffer(buffer, targetJitterFrames);

        const auto* chL = buffer.getReadPointer(0);
        const auto* chR = (numChannels > 1) ? buffer.getReadPointer(1) : chL;
        const int framesToCopy = juce::jmin(numSamples, static_cast<int>(captureInterleavedScratch.size() / 2));
        for (int i = 0; i < framesToCopy; ++i)
        {
            captureInterleavedScratch[static_cast<size_t>(i * 2)]     = chL[i];
            captureInterleavedScratch[static_cast<size_t>(i * 2 + 1)] = chR[i];
        }
        capturedAudioPrepared = true;

        const float pL = buffer.getMagnitude(0, 0, numSamples);
        const float pR = numChannels > 1 ? buffer.getMagnitude(1, 0, numSamples) : pL;
        peakL.store(pL, std::memory_order_relaxed);
        peakR.store(pR, std::memory_order_relaxed);
        blockPeak = juce::jmax(pL, pR);
    }
    else
    {
        peakL.store(0.0f, std::memory_order_relaxed);
        peakR.store(0.0f, std::memory_order_relaxed);
    }
#endif

    // 5. Auto-Capture state machine (zero-click capture on incoming audio/MIDI)
    const bool manualRec = capturing.load(std::memory_order_relaxed);
    const bool hasSignal = (blockPeak > 0.003f) || (!midiMessages.isEmpty());

    if (!manualRec && getAutoCaptureEnabled())
    {
        const bool wasAuto = autoCaptureActive.load(std::memory_order_relaxed);
        if (!wasAuto && hasSignal)
        {
            pendingClearStorage.store(true, std::memory_order_release);
            captureSampleCounter.store(0, std::memory_order_relaxed);
            silentSamplesInAuto = 0;
            autoCaptureActive.store(true, std::memory_order_release);
        }
        else if (wasAuto)
        {
            if (hasSignal)
            {
                silentSamplesInAuto = 0;
            }
            else
            {
                silentSamplesInAuto += numSamples;
                const double sr = currentSampleRate.load(std::memory_order_relaxed);
                const int64_t silenceThreshold = static_cast<int64_t>((sr > 0.0 ? sr : 48000.0) * 1.5);
                if (silentSamplesInAuto >= silenceThreshold)
                {
                    autoCaptureActive.store(false, std::memory_order_release);
                    pendingTrimTail.store(true, std::memory_order_release);
                }
            }
        }
    }
    else if (!manualRec && autoCaptureActive.load(std::memory_order_relaxed))
    {
        autoCaptureActive.store(false, std::memory_order_release);
    }

    // 6. Push audio & MIDI into lock-free Capture FIFOs
    const bool isRec = manualRec || autoCaptureActive.load(std::memory_order_relaxed);
    if (isRec)
    {
        const int64_t blockStartSample = captureSampleCounter.load(std::memory_order_relaxed);

        if (auto* ph = getPlayHead())
        {
            if (auto pos = ph->getPosition())
            {
                if (auto bpm = pos->getBpm())
                    if (*bpm > 20.0 && *bpm < 400.0)
                        captureBpm.store(*bpm, std::memory_order_relaxed);
            }
        }

        for (const auto metadata : midiMessages)
        {
            const auto msg = metadata.getMessage();
            if (msg.getRawDataSize() > 0 && msg.getRawDataSize() <= audiolink::kMaxMidiBytes)
                captureMidiFifo.push(msg.getRawData(), msg.getRawDataSize(), blockStartSample + metadata.samplePosition);
        }

       #if !AUDIOLINK_MIDI_FX_ONLY
        if (capturedAudioPrepared && numSamples > 0)
        {
            const int framesToCopy = juce::jmin(numSamples, static_cast<int>(captureInterleavedScratch.size() / 2));
            captureAudioFifo.pushInterleaved(captureInterleavedScratch.data(), framesToCopy, 2);
        }
       #endif

        captureSampleCounter.fetch_add(numSamples, std::memory_order_relaxed);
    }

    if (wokeSender && senderThread)
        senderThread->wakeUp();
}

void AudioLinkProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    state.setProperty("targetIp", getTargetIp(), nullptr);
    std::unique_ptr<juce::XmlElement> xml(state.createXml());
    copyXmlToBinary(*xml, destData);
}

void AudioLinkProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    std::unique_ptr<juce::XmlElement> xmlState(getXmlFromBinary(data, sizeInBytes));
    if (xmlState != nullptr && xmlState->hasTagName(apvts.state.getType()))
    {
        auto tree = juce::ValueTree::fromXml(*xmlState);
        if (tree.hasProperty("targetIp"))
            setTargetIp(tree.getProperty("targetIp").toString());
        apvts.replaceState(tree);
    }
}

juce::AudioProcessorEditor* AudioLinkProcessor::createEditor()
{
    return new AudioLinkEditor(*this);
}

// ==============================================================================
// Capture & Drag-and-Drop Export
// ==============================================================================
void AudioLinkProcessor::setCapturing(bool shouldCapture)
{
    if (shouldCapture)
    {
        autoCaptureActive.store(false, std::memory_order_release);
        clearCapture();
        captureSampleCounter.store(0, std::memory_order_relaxed);
        capturing.store(true, std::memory_order_release);
    }
    else
    {
        capturing.store(false, std::memory_order_release);
        autoCaptureActive.store(false, std::memory_order_release);
        drainCaptureFifos();
    }
}

void AudioLinkProcessor::clearCapture()
{
    capturing.store(false, std::memory_order_release);
    autoCaptureActive.store(false, std::memory_order_release);
    pendingClearStorage.store(false, std::memory_order_release);
    pendingTrimTail.store(false, std::memory_order_release);
    captureAudioFifo.reset();
    captureMidiFifo.reset();
    captureSampleCounter.store(0, std::memory_order_relaxed);

    const juce::ScopedLock sl(captureStorageLock);
    capturedAudioL.clear();
    capturedAudioR.clear();
    capturedMidiEvents.clear();
}

void AudioLinkProcessor::drainCaptureFifos()
{
    if (pendingClearStorage.exchange(false, std::memory_order_acq_rel))
    {
        const juce::ScopedLock sl(captureStorageLock);
        capturedAudioL.clear();
        capturedAudioR.clear();
        capturedMidiEvents.clear();
    }

    constexpr int kChunk = 2048;
    float tmpL[kChunk];
    float tmpR[kChunk];

    // Limit to 5 minutes at 48kHz (~14.4M frames) to protect RAM
    constexpr size_t kMaxFrames = 48000 * 300;

    while (true)
    {
        const int n = captureAudioFifo.popUpTo(tmpL, tmpR, kChunk);
        if (n <= 0)
            break;

        const juce::ScopedLock sl(captureStorageLock);
        if (capturedAudioL.size() + static_cast<size_t>(n) <= kMaxFrames)
        {
            capturedAudioL.insert(capturedAudioL.end(), tmpL, tmpL + n);
            capturedAudioR.insert(capturedAudioR.end(), tmpR, tmpR + n);
        }
    }

    audiolink::TimestampedMidiItem item;
    while (captureMidiFifo.pop(item))
    {
        const juce::ScopedLock sl(captureStorageLock);
        if (capturedMidiEvents.size() < 200000)
            capturedMidiEvents.push_back(item);
    }

    if (pendingTrimTail.exchange(false, std::memory_order_acq_rel))
    {
        const juce::ScopedLock sl(captureStorageLock);
        const double sr = currentSampleRate.load(std::memory_order_relaxed);
        const size_t padFrames = static_cast<size_t>((sr > 0.0 ? sr : 48000.0) * 0.06); // keep 60ms natural tail
        size_t lastAudible = 0;
        for (size_t i = capturedAudioL.size(); i > 0; --i)
        {
            if (std::abs(capturedAudioL[i - 1]) > 0.002f || std::abs(capturedAudioR[i - 1]) > 0.002f)
            {
                lastAudible = i;
                break;
            }
        }
        if (lastAudible > 0)
        {
            const size_t newSize = juce::jmin(capturedAudioL.size(), lastAudible + padFrames);
            capturedAudioL.resize(newSize);
            capturedAudioR.resize(newSize);
        }
    }
}

double AudioLinkProcessor::getCapturedAudioSeconds() const
{
    const double sr = currentSampleRate.load(std::memory_order_relaxed);
    if (sr <= 0.0)
        return 0.0;
    const juce::ScopedLock sl(captureStorageLock);
    return static_cast<double>(capturedAudioL.size()) / sr;
}

int AudioLinkProcessor::getCapturedMidiCount() const
{
    const juce::ScopedLock sl(captureStorageLock);
    return static_cast<int>(capturedMidiEvents.size());
}

juce::File AudioLinkProcessor::exportCapturedAudioToTempWav()
{
    drainCaptureFifos();

    std::vector<float> copyL, copyR;
    {
        const juce::ScopedLock sl(captureStorageLock);
        if (capturedAudioL.empty())
            return {};
        copyL = capturedAudioL;
        copyR = capturedAudioR;
    }

    const double sr = currentSampleRate.load(std::memory_order_relaxed);
    auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("AudioLinkCaptures");
    tempDir.createDirectory();

    const auto stamp = juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S");
    auto outFile = tempDir.getChildFile("AudioLink_Ch" + juce::String(getCurrentChannel()) + "_" + stamp + ".wav");
    outFile.deleteFile();

    juce::WavAudioFormat wavFormat;
    if (auto stream = std::unique_ptr<juce::FileOutputStream>(outFile.createOutputStream()))
    {
        if (auto writer = std::unique_ptr<juce::AudioFormatWriter>(
                wavFormat.createWriterFor(stream.get(), sr > 0.0 ? sr : 48000.0, 2, 24, {}, 0)))
        {
            stream.release(); // writer now owns stream
            const float* channels[2] = { copyL.data(), copyR.data() };
            writer->writeFromFloatArrays(channels, 2, static_cast<int>(copyL.size()));
            return outFile;
        }
    }

    return {};
}

juce::File AudioLinkProcessor::exportCapturedMidiToTempFile()
{
    drainCaptureFifos();

    std::vector<audiolink::TimestampedMidiItem> copyMidi;
    {
        const juce::ScopedLock sl(captureStorageLock);
        if (capturedMidiEvents.empty())
            return {};
        copyMidi = capturedMidiEvents;
    }

    const double sr = currentSampleRate.load(std::memory_order_relaxed);
    const double bpm = captureBpm.load(std::memory_order_relaxed);
    constexpr short kTicksPerQuarter = 960;

    juce::MidiMessageSequence seq;
    // Set tempo meta event at tick 0
    const int microsecsPerQuarter = static_cast<int>(60000000.0 / (bpm > 0.0 ? bpm : 120.0));
    seq.addEvent(juce::MidiMessage::tempoMetaEvent(microsecsPerQuarter), 0.0);

    const int64_t firstOffset = copyMidi.front().sampleOffset;
    const double ticksPerSecond = (bpm / 60.0) * static_cast<double>(kTicksPerQuarter);

    for (const auto& item : copyMidi)
    {
        const double sec = static_cast<double>(juce::jmax<int64_t>(0, item.sampleOffset - firstOffset))
                           / (sr > 0.0 ? sr : 48000.0);
        const double tick = sec * ticksPerSecond;
        seq.addEvent(juce::MidiMessage(item.data, item.length), tick);
    }
    seq.updateMatchedPairs();

    juce::MidiFile midiFile;
    midiFile.setTicksPerQuarterNote(kTicksPerQuarter);
    midiFile.addTrack(seq);

    auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("AudioLinkCaptures");
    tempDir.createDirectory();

    const auto stamp = juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S");
    auto outFile = tempDir.getChildFile("AudioLink_Ch" + juce::String(getCurrentChannel()) + "_" + stamp + ".mid");
    outFile.deleteFile();

    if (auto stream = std::unique_ptr<juce::FileOutputStream>(outFile.createOutputStream()))
    {
        if (midiFile.writeTo(*stream))
            return outFile;
    }

    return {};
}

// ==============================================================================
// NetworkSenderThread
// ==============================================================================
AudioLinkProcessor::NetworkSenderThread::NetworkSenderThread(AudioLinkProcessor& ownerRef)
    : juce::Thread("AudioLinkSender"), owner(ownerRef)
{
}

void AudioLinkProcessor::NetworkSenderThread::run()
{
    juce::DatagramSocket socket(false, juce::SocketOptions{}.withSendBufferSize(512 * 1024));
    socket.bindToPort(0);

    std::vector<uint8_t> packetBuf(sizeof(audiolink::PacketHeader) + audiolink::kMaxAudioFramesPerPacket * 2 * sizeof(float));
    std::array<float, audiolink::kMaxAudioFramesPerPacket> popL {};
    std::array<float, audiolink::kMaxAudioFramesPerPacket> popR {};

    while (!threadShouldExit())
    {
        bool didWork = false;
        const auto destIp = owner.getResolvedTargetIp();
        const int channel = owner.getCurrentChannel();
        const int midiPort = audiolink::getMidiPortForChannel(channel);
        const int audioPort = audiolink::getAudioPortForChannel(channel);

        // 1. Drain MIDI queue immediately
        audiolink::MidiEventItem midiItem;
        while (owner.txMidiRing.pop(midiItem))
        {
            audiolink::PacketHeader hdr;
            hdr.magic = audiolink::kMagic;
            hdr.type = static_cast<uint8_t>(audiolink::PacketType::Midi);
            hdr.channels = 0;
            hdr.payloadSize = midiItem.length;
            hdr.sequence = ++midiSeq;
            hdr.sampleRate = static_cast<uint32_t>(owner.currentSampleRate.load(std::memory_order_relaxed));

            std::memcpy(packetBuf.data(), &hdr, sizeof(hdr));
            std::memcpy(packetBuf.data() + sizeof(hdr), midiItem.data, midiItem.length);

            socket.write(destIp, midiPort, packetBuf.data(), static_cast<int>(sizeof(hdr) + midiItem.length));
            owner.lastTxMs.store(static_cast<int64_t>(juce::Time::getMillisecondCounterHiRes()), std::memory_order_relaxed);
            didWork = true;
        }

        // 2. Drain Audio queue in MTU-safe chunks (128 frames) without dropping host blocks
        while (owner.txAudioRing.getNumReady() >= audiolink::kMaxAudioFramesPerPacket)
        {
            const int popped = owner.txAudioRing.popUpTo(popL.data(), popR.data(), audiolink::kMaxAudioFramesPerPacket);
            if (popped < audiolink::kMaxAudioFramesPerPacket)
                break;

            audiolink::PacketHeader hdr;
            hdr.magic = audiolink::kMagic;
            hdr.type = static_cast<uint8_t>(audiolink::PacketType::Audio);
            hdr.channels = 2;
            hdr.payloadSize = static_cast<uint16_t>(audiolink::kMaxAudioFramesPerPacket);
            hdr.sequence = ++audioSeq;
            hdr.sampleRate = static_cast<uint32_t>(owner.currentSampleRate.load(std::memory_order_relaxed));

            std::memcpy(packetBuf.data(), &hdr, sizeof(hdr));
            auto* dst = reinterpret_cast<float*>(packetBuf.data() + sizeof(hdr));
            for (int i = 0; i < audiolink::kMaxAudioFramesPerPacket; ++i)
            {
                dst[i * 2]     = popL[static_cast<size_t>(i)];
                dst[i * 2 + 1] = popR[static_cast<size_t>(i)];
            }

            const int totalBytes = static_cast<int>(sizeof(hdr) + audiolink::kMaxAudioFramesPerPacket * 2 * sizeof(float));
            socket.write(destIp, audioPort, packetBuf.data(), totalBytes);
            owner.lastTxMs.store(static_cast<int64_t>(juce::Time::getMillisecondCounterHiRes()), std::memory_order_relaxed);
            didWork = true;
        }

        if (!didWork)
            wakeEvent.wait(5);
    }
}

// ==============================================================================
// NetworkReceiverThread
// ==============================================================================
AudioLinkProcessor::NetworkReceiverThread::NetworkReceiverThread(AudioLinkProcessor& ownerRef)
    : juce::Thread("AudioLinkReceiver"), owner(ownerRef)
{
}

void AudioLinkProcessor::NetworkReceiverThread::run()
{
    std::unique_ptr<juce::DatagramSocket> audioSocket;
    std::unique_ptr<juce::DatagramSocket> midiSocket;
    int boundAudioPort = -1;
    int boundMidiPort = -1;

    std::vector<uint8_t> recvBuf(4096);
    std::vector<float> srcL(audiolink::kMaxAudioFramesPerPacket + 2, 0.0f);
    std::vector<float> srcR(audiolink::kMaxAudioFramesPerPacket + 2, 0.0f);
    std::vector<float> resampledInterleaved(audiolink::kMaxAudioFramesPerPacket * 8, 0.0f);

    double lastBeaconMs = 0.0;
    double lastDrainMs = 0.0;
    double lastAudioPacketMs = 0.0;
    uint32_t lastAudioSeq = 0;
    bool hasLastAudioSeq = false;

    double resamplePhase = 0.0;
    float prevSampleL = 0.0f;
    float prevSampleR = 0.0f;

    while (!threadShouldExit())
    {
        const auto mode = owner.getCurrentMode();
        const int channel = owner.getCurrentChannel();

        const double nowMs = juce::Time::getMillisecondCounterHiRes();
        if (nowMs - lastBeaconMs >= 1000.0)
        {
            owner.discovery->broadcastPresence(owner.instanceId, channel, mode);
            lastBeaconMs = nowMs;
        }

        const bool wantsRecvAudio = (mode == audiolink::PluginMode::InstrumentLink || mode == audiolink::PluginMode::ReceiveAudio);
        const bool wantsRecvMidi  = (mode == audiolink::PluginMode::ReceiveMidi);

        const int desiredAudioPort = wantsRecvAudio ? audiolink::getAudioPortForChannel(channel) : -1;
        const int desiredMidiPort  = wantsRecvMidi  ? audiolink::getMidiPortForChannel(channel)  : -1;

        if (desiredAudioPort != boundAudioPort)
        {
            audioSocket.reset();
            boundAudioPort = -1;
            owner.rxAudioRing.reset();
            hasLastAudioSeq = false;
            resamplePhase = 0.0;
            prevSampleL = 0.0f;
            prevSampleR = 0.0f;

            if (desiredAudioPort > 0)
            {
                auto s = std::make_unique<juce::DatagramSocket>(true, juce::SocketOptions{}.withReceiveBufferSize(512 * 1024));
                if (s->bindToPort(desiredAudioPort))
                {
                    audioSocket = std::move(s);
                    boundAudioPort = desiredAudioPort;
                }
            }
        }

        if (desiredMidiPort != boundMidiPort)
        {
            midiSocket.reset();
            boundMidiPort = -1;
            owner.rxMidiRing.reset();

            if (desiredMidiPort > 0)
            {
                auto s = std::make_unique<juce::DatagramSocket>(true, juce::SocketOptions{}.withReceiveBufferSize(128 * 1024));
                if (s->bindToPort(desiredMidiPort))
                {
                    midiSocket = std::move(s);
                    boundMidiPort = desiredMidiPort;
                }
            }
        }

        bool gotPacket = false;

        // Drain ALL queued audio packets in a tight loop to handle Wi-Fi LAN bursts cleanly
        if (audioSocket != nullptr && audioSocket->waitUntilReady(true, 2) > 0)
        {
            int burstCount = 0;
            do
            {
                juce::String senderIp;
                int senderPort = 0;
                const int bytesRead = audioSocket->read(recvBuf.data(), static_cast<int>(recvBuf.size()), false, senderIp, senderPort);
                if (bytesRead >= static_cast<int>(sizeof(audiolink::PacketHeader)))
                {
                    audiolink::PacketHeader hdr;
                    std::memcpy(&hdr, recvBuf.data(), sizeof(hdr));
                    if (hdr.magic == audiolink::kMagic && hdr.type == static_cast<uint8_t>(audiolink::PacketType::Audio))
                    {
                        const int numFrames = static_cast<int>(hdr.payloadSize);
                        const int expectedPayload = numFrames * static_cast<int>(hdr.channels) * static_cast<int>(sizeof(float));
                        if (numFrames > 0 && hdr.channels >= 1 && hdr.channels <= 2
                            && bytesRead >= static_cast<int>(sizeof(hdr)) + expectedPayload)
                        {
                            const double pktNowMs = juce::Time::getMillisecondCounterHiRes();
                            const bool streamReset = (!hasLastAudioSeq) || ((pktNowMs - lastAudioPacketMs) > 500.0);
                            const int32_t seqDiff = static_cast<int32_t>(hdr.sequence - lastAudioSeq);

                            // Accept if stream just started/restarted, or packet is newer (or sender restarted seq)
                            if (streamReset || seqDiff > 0 || seqDiff < -100)
                            {
                                lastAudioSeq = hdr.sequence;
                                hasLastAudioSeq = true;
                                lastAudioPacketMs = pktNowMs;

                                const auto* samples = reinterpret_cast<const float*>(recvBuf.data() + sizeof(hdr));
                                const double dstRate = owner.currentSampleRate.load(std::memory_order_relaxed);
                                const double srcRate = (hdr.sampleRate >= 8000 && hdr.sampleRate <= 384000)
                                                       ? static_cast<double>(hdr.sampleRate) : dstRate;

                                if (dstRate <= 0.0 || std::abs(srcRate - dstRate) < 1.0)
                                {
                                    owner.rxAudioRing.pushInterleaved(samples, numFrames, hdr.channels);
                                }
                                else
                                {
                                    // Linear-interpolation resampling when Mac Logic & Windows Bitwig sample rates differ
                                    if (static_cast<size_t>(numFrames + 2) > srcL.size())
                                    {
                                        srcL.resize(static_cast<size_t>(numFrames + 2), 0.0f);
                                        srcR.resize(static_cast<size_t>(numFrames + 2), 0.0f);
                                    }

                                    srcL[0] = prevSampleL;
                                    srcR[0] = prevSampleR;
                                    for (int i = 0; i < numFrames; ++i)
                                    {
                                        const float l = samples[i * hdr.channels];
                                        const float r = (hdr.channels > 1) ? samples[i * hdr.channels + 1] : l;
                                        srcL[static_cast<size_t>(i + 1)] = l;
                                        srcR[static_cast<size_t>(i + 1)] = r;
                                    }

                                    const double step = srcRate / dstRate;
                                    const int maxOutFrames = static_cast<int>(std::ceil(static_cast<double>(numFrames) / step)) + 4;
                                    if (static_cast<size_t>(maxOutFrames * 2) > resampledInterleaved.size())
                                        resampledInterleaved.resize(static_cast<size_t>(maxOutFrames * 2), 0.0f);

                                    int outCount = 0;
                                    while (resamplePhase < static_cast<double>(numFrames))
                                    {
                                        const int idx0 = static_cast<int>(resamplePhase);
                                        const int idx1 = idx0 + 1;
                                        const float frac = static_cast<float>(resamplePhase - static_cast<double>(idx0));
                                        resampledInterleaved[static_cast<size_t>(outCount * 2)] =
                                            srcL[static_cast<size_t>(idx0)] + (srcL[static_cast<size_t>(idx1)] - srcL[static_cast<size_t>(idx0)]) * frac;
                                        resampledInterleaved[static_cast<size_t>(outCount * 2 + 1)] =
                                            srcR[static_cast<size_t>(idx0)] + (srcR[static_cast<size_t>(idx1)] - srcR[static_cast<size_t>(idx0)]) * frac;
                                        ++outCount;
                                        resamplePhase += step;
                                    }
                                    resamplePhase -= static_cast<double>(numFrames);
                                    prevSampleL = srcL[static_cast<size_t>(numFrames)];
                                    prevSampleR = srcR[static_cast<size_t>(numFrames)];

                                    if (outCount > 0)
                                        owner.rxAudioRing.pushInterleaved(resampledInterleaved.data(), outCount, 2);
                                }

                                owner.lastRxAudioMs.store(static_cast<int64_t>(pktNowMs), std::memory_order_relaxed);
                                if (senderIp.isNotEmpty())
                                    owner.discovery->recordActivePeerForChannel(channel, senderIp);
                                gotPacket = true;
                            }
                        }
                    }
                }
                ++burstCount;
            } while (burstCount < 64 && !threadShouldExit() && audioSocket->waitUntilReady(true, 0) > 0);
        }

        // Drain ALL queued MIDI packets
        if (midiSocket != nullptr && midiSocket->waitUntilReady(true, (audioSocket == nullptr) ? 2 : 0) > 0)
        {
            int burstCount = 0;
            do
            {
                juce::String senderIp;
                int senderPort = 0;
                const int bytesRead = midiSocket->read(recvBuf.data(), static_cast<int>(recvBuf.size()), false, senderIp, senderPort);
                if (bytesRead >= static_cast<int>(sizeof(audiolink::PacketHeader)))
                {
                    audiolink::PacketHeader hdr;
                    std::memcpy(&hdr, recvBuf.data(), sizeof(hdr));
                    if (hdr.magic == audiolink::kMagic && hdr.type == static_cast<uint8_t>(audiolink::PacketType::Midi))
                    {
                        if (hdr.payloadSize > 0 && hdr.payloadSize <= audiolink::kMaxMidiBytes
                            && bytesRead >= static_cast<int>(sizeof(hdr)) + hdr.payloadSize)
                        {
                            owner.rxMidiRing.push(recvBuf.data() + sizeof(hdr), hdr.payloadSize);
                            owner.lastRxMidiMs.store(static_cast<int64_t>(juce::Time::getMillisecondCounterHiRes()), std::memory_order_relaxed);
                            if (senderIp.isNotEmpty())
                                owner.discovery->recordActivePeerForChannel(channel, senderIp);
                            gotPacket = true;
                        }
                    }
                }
                ++burstCount;
            } while (burstCount < 64 && !threadShouldExit() && midiSocket->waitUntilReady(true, 0) > 0);
        }

        // Throttle capture FIFO draining to ~30ms so we don't contend on locks during audio packet bursts
        if (nowMs - lastDrainMs >= 30.0)
        {
            owner.drainCaptureFifos();
            lastDrainMs = nowMs;
        }

        if (!gotPacket && audioSocket == nullptr && midiSocket == nullptr)
            juce::Thread::sleep(15);
    }
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new AudioLinkProcessor();
}
