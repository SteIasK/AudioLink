#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include "Protocol.h"
#include "DiscoveryService.h"
#include <atomic>
#include <memory>

class AudioLinkProcessor : public juce::AudioProcessor
{
public:
    AudioLinkProcessor();
    ~AudioLinkProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;

    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override
    {
       #if AUDIOLINK_MIDI_FX_ONLY
        return true;
       #else
        return false;
       #endif
    }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    // Configuration helpers
    juce::AudioProcessorValueTreeState& getAPVTS() { return apvts; }
    juce::String getTargetIp() const;
    juce::String getResolvedTargetIp() const;
    void setTargetIp(const juce::String& newIp);
    std::vector<audiolink::DiscoveredPeer> getOnlinePeers() const;

    audiolink::PluginMode getCurrentMode() const;
    int getCurrentChannel() const;
    float getBufferMs() const;
    bool getMuteLocalOnSend() const;
    bool getAutoCaptureEnabled() const;

    // Live telemetry for UI
    bool isAudioReceivingActive() const;
    bool isMidiReceivingActive() const;
    bool isTxActive() const;
    float getPeakL() const { return peakL.load(std::memory_order_relaxed); }
    float getPeakR() const { return peakR.load(std::memory_order_relaxed); }
    float getCurrentBufferedMs() const;
    juce::String getLocalLanIp() const { return cachedLocalIp; }

    // Capture & Drag-and-Drop Export
    void setCapturing(bool shouldCapture);
    bool isCapturing() const { return capturing.load(std::memory_order_relaxed) || autoCaptureActive.load(std::memory_order_relaxed); }
    bool isManualCapturing() const { return capturing.load(std::memory_order_relaxed); }
    bool isAutoCapturingNow() const { return autoCaptureActive.load(std::memory_order_relaxed); }
    void clearCapture();
    void drainCaptureFifos();
    double getCapturedAudioSeconds() const;
    int getCapturedMidiCount() const;
    juce::File exportCapturedAudioToTempWav();
    juce::File exportCapturedMidiToTempFile();

    static bool isMidiFxBuild()
    {
       #if AUDIOLINK_MIDI_FX_ONLY
        return true;
       #else
        return false;
       #endif
    }

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();

    class NetworkSenderThread : public juce::Thread
    {
    public:
        explicit NetworkSenderThread(AudioLinkProcessor& ownerRef);
        void run() override;
        void wakeUp() { wakeEvent.signal(); }
    private:
        AudioLinkProcessor& owner;
        juce::WaitableEvent wakeEvent;
        uint32_t audioSeq = 0;
        uint32_t midiSeq = 0;
    };

    class NetworkReceiverThread : public juce::Thread
    {
    public:
        explicit NetworkReceiverThread(AudioLinkProcessor& ownerRef);
        void run() override;
    private:
        AudioLinkProcessor& owner;
    };

    juce::AudioProcessorValueTreeState apvts;
    juce::SharedResourcePointer<audiolink::DiscoveryService> discovery;
    uint32_t instanceId = 0;

    mutable juce::CriticalSection ipLock;
    juce::String targetIp { "Auto" };
    juce::String cachedLocalIp { "127.0.0.1" };

    std::atomic<double> currentSampleRate { 48000.0 };

    // Audio & MIDI lock-free queues
    audiolink::StereoRingBuffer rxAudioRing { 65536 };
    audiolink::StereoRingBuffer txAudioRing { 32768 };
    audiolink::MidiRingBuffer   rxMidiRing  { 512 };
    audiolink::MidiRingBuffer   txMidiRing  { 512 };

    // Telemetry
    std::atomic<int64_t> lastRxAudioMs { 0 };
    std::atomic<int64_t> lastRxMidiMs  { 0 };
    std::atomic<int64_t> lastTxMs      { 0 };
    std::atomic<float>   peakL         { 0.0f };
    std::atomic<float>   peakR         { 0.0f };

    // Scratch buffer used only in processBlock (no heap allocation in audio callback)
    std::vector<float> txInterleavedScratch;
    std::vector<float> captureInterleavedScratch;

    // Lock-free Capture FIFOs (audio thread writes, UI/drain thread reads)
    std::atomic<bool> capturing { false };          // Manual REC
    std::atomic<bool> autoCaptureActive { false };  // Auto-triggered REC
    std::atomic<bool> pendingClearStorage { false };
    std::atomic<bool> pendingTrimTail { false };
    int64_t silentSamplesInAuto = 0;

    std::atomic<int64_t> captureSampleCounter { 0 };
    std::atomic<double> captureBpm { 120.0 };
    audiolink::StereoRingBuffer captureAudioFifo { 65536 };
    audiolink::TimestampedMidiRingBuffer captureMidiFifo { 2048 };

    mutable juce::CriticalSection captureStorageLock;
    std::vector<float> capturedAudioL;
    std::vector<float> capturedAudioR;
    std::vector<audiolink::TimestampedMidiItem> capturedMidiEvents;

    std::unique_ptr<NetworkSenderThread> senderThread;
    std::unique_ptr<NetworkReceiverThread> receiverThread;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AudioLinkProcessor)
};
