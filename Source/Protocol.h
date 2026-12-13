#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

namespace audiolink
{

static constexpr uint32_t kMagic = 0x414C4E4B; // "ALNK"
static constexpr uint16_t kDiscoveryPort = 49150;
static constexpr uint16_t kBasePort = 49152;   // Channel 1 -> MIDI: 49152, Audio: 49153
static constexpr int kMaxAudioFramesPerPacket = 128; // 128 * 2ch * 4B = 1024B (< Ethernet MTU)
static constexpr int kMaxMidiBytes = 64;

enum class PacketType : uint8_t
{
    Audio  = 1,
    Midi   = 2,
    Beacon = 3
};

enum class PluginMode : int
{
    InstrumentLink = 0, // Send MIDI + Receive Audio (for Bitwig Instrument Track)
    SendAudio      = 1, // Send Audio only (for Logic Audio FX slot)
    ReceiveAudio   = 2, // Receive Audio only
    SendAudioMidi  = 3, // Send both Audio and MIDI
    ReceiveMidi    = 4  // Receive MIDI only (default for AudioLink MIDI FX)
};

#pragma pack(push, 1)
struct PacketHeader
{
    uint32_t magic = kMagic;
    uint8_t  type  = 0;
    uint8_t  channels = 2;
    uint16_t payloadSize = 0; // Frames for Audio, Bytes for MIDI
    uint32_t sequence = 0;
    uint32_t sampleRate = 48000;
};

struct BeaconPacket
{
    uint32_t magic = kMagic;
    uint8_t  type  = static_cast<uint8_t>(PacketType::Beacon);
    uint8_t  channel = 1;
    uint8_t  mode = 0;
    uint8_t  reserved = 0;
    uint32_t instanceId = 0;
    char     hostName[32] {};
};
#pragma pack(pop)

inline int getMidiPortForChannel(int channel1To16)
{
    const int ch = juce::jlimit(1, 16, channel1To16);
    return static_cast<int>(kBasePort) + (ch - 1) * 2;
}

inline int getAudioPortForChannel(int channel1To16)
{
    const int ch = juce::jlimit(1, 16, channel1To16);
    return static_cast<int>(kBasePort) + (ch - 1) * 2 + 1;
}

// ==============================================================================
// Lock-Free Stereo Audio Ring Buffer (SPSC)
// ==============================================================================
class StereoRingBuffer
{
public:
    explicit StereoRingBuffer(int capacityFrames = 65536)
        : fifo(capacityFrames),
          leftData(static_cast<size_t>(capacityFrames), 0.0f),
          rightData(static_cast<size_t>(capacityFrames), 0.0f)
    {
    }

    void reset()
    {
        fifo.reset();
        primed.store(false, std::memory_order_relaxed);
    }

    void pushInterleaved(const float* interleaved, int numFrames, int numChannels)
    {
        if (numFrames <= 0)
            return;

        int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
        fifo.prepareToWrite(numFrames, start1, size1, start2, size2);

        int srcIdx = 0;
        for (int i = 0; i < size1; ++i)
        {
            const float l = interleaved[srcIdx * numChannels];
            const float r = (numChannels > 1) ? interleaved[srcIdx * numChannels + 1] : l;
            leftData[static_cast<size_t>(start1 + i)]  = l;
            rightData[static_cast<size_t>(start1 + i)] = r;
            ++srcIdx;
        }
        for (int i = 0; i < size2; ++i)
        {
            const float l = interleaved[srcIdx * numChannels];
            const float r = (numChannels > 1) ? interleaved[srcIdx * numChannels + 1] : l;
            leftData[static_cast<size_t>(start2 + i)]  = l;
            rightData[static_cast<size_t>(start2 + i)] = r;
            ++srcIdx;
        }

        fifo.finishedWrite(size1 + size2);
    }

    // Returns true if audio was read, false on underrun (outputs silence)
    bool popToBuffer(juce::AudioBuffer<float>& dest, int targetJitterFrames)
    {
        const int numSamples = dest.getNumSamples();
        int ready = fifo.getNumReady();

        // Consumer-side overrun trimming (strict SPSC safe)
        // Give generous headroom for Wi-Fi LAN burst arrivals
        const int maxAllowed = juce::jmax(targetJitterFrames * 3 + numSamples * 2, numSamples * 6);
        if (ready > maxAllowed)
        {
            const int toDrop = ready - juce::jmax(targetJitterFrames, numSamples);
            if (toDrop > 0)
            {
                fifo.finishedRead(toDrop);
                ready = fifo.getNumReady();
            }
        }

        bool justPrimed = false;
        if (!primed.load(std::memory_order_relaxed))
        {
            if (ready < juce::jmax(numSamples, targetJitterFrames))
            {
                dest.clear();
                return false;
            }
            primed.store(true, std::memory_order_relaxed);
            justPrimed = true;
        }

        if (ready < numSamples)
        {
            // Underrun: gracefully fade out any remaining samples to avoid harsh clicks
            primed.store(false, std::memory_order_relaxed);
            dest.clear();
            if (ready > 0)
            {
                int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
                fifo.prepareToRead(ready, start1, size1, start2, size2);
                auto* outL = dest.getWritePointer(0);
                auto* outR = (dest.getNumChannels() > 1) ? dest.getWritePointer(1) : nullptr;
                if (size1 > 0)
                {
                    std::memcpy(outL, leftData.data() + start1, static_cast<size_t>(size1) * sizeof(float));
                    if (outR != nullptr)
                        std::memcpy(outR, rightData.data() + start1, static_cast<size_t>(size1) * sizeof(float));
                }
                if (size2 > 0)
                {
                    std::memcpy(outL + size1, leftData.data() + start2, static_cast<size_t>(size2) * sizeof(float));
                    if (outR != nullptr)
                        std::memcpy(outR + size1, rightData.data() + start2, static_cast<size_t>(size2) * sizeof(float));
                }
                fifo.finishedRead(size1 + size2);

                const int fadeLen = juce::jmin(ready, 32);
                const int fadeStart = ready - fadeLen;
                for (int i = 0; i < fadeLen; ++i)
                {
                    const float gain = 1.0f - static_cast<float>(i + 1) / static_cast<float>(fadeLen);
                    outL[fadeStart + i] *= gain;
                    if (outR != nullptr)
                        outR[fadeStart + i] *= gain;
                }
            }
            return false;
        }

        int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
        fifo.prepareToRead(numSamples, start1, size1, start2, size2);

        auto* outL = dest.getWritePointer(0);
        auto* outR = (dest.getNumChannels() > 1) ? dest.getWritePointer(1) : nullptr;

        if (size1 > 0)
        {
            std::memcpy(outL, leftData.data() + start1, static_cast<size_t>(size1) * sizeof(float));
            if (outR != nullptr)
                std::memcpy(outR, rightData.data() + start1, static_cast<size_t>(size1) * sizeof(float));
        }
        if (size2 > 0)
        {
            std::memcpy(outL + size1, leftData.data() + start2, static_cast<size_t>(size2) * sizeof(float));
            if (outR != nullptr)
                std::memcpy(outR + size1, rightData.data() + start2, static_cast<size_t>(size2) * sizeof(float));
        }

        fifo.finishedRead(size1 + size2);

        if (justPrimed)
        {
            const int fadeLen = juce::jmin(numSamples, 32);
            for (int i = 0; i < fadeLen; ++i)
            {
                const float gain = static_cast<float>(i) / static_cast<float>(fadeLen);
                outL[i] *= gain;
                if (outR != nullptr)
                    outR[i] *= gain;
            }
        }
        return true;
    }

    int popUpTo(float* dstL, float* dstR, int maxFrames)
    {
        const int ready = fifo.getNumReady();
        const int toRead = juce::jmin(ready, maxFrames);
        if (toRead <= 0)
            return 0;

        int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
        fifo.prepareToRead(toRead, start1, size1, start2, size2);

        if (size1 > 0)
        {
            std::memcpy(dstL, leftData.data() + start1, static_cast<size_t>(size1) * sizeof(float));
            std::memcpy(dstR, rightData.data() + start1, static_cast<size_t>(size1) * sizeof(float));
        }
        if (size2 > 0)
        {
            std::memcpy(dstL + size1, leftData.data() + start2, static_cast<size_t>(size2) * sizeof(float));
            std::memcpy(dstR + size1, rightData.data() + start2, static_cast<size_t>(size2) * sizeof(float));
        }

        fifo.finishedRead(size1 + size2);
        return size1 + size2;
    }

    int getNumReady() const { return fifo.getNumReady(); }

private:
    juce::AbstractFifo fifo;
    std::vector<float> leftData;
    std::vector<float> rightData;
    std::atomic<bool> primed { false };
};

// ==============================================================================
// Lock-Free MIDI Event Ring Buffer (SPSC)
// ==============================================================================
struct MidiEventItem
{
    uint8_t data[kMaxMidiBytes] {};
    uint8_t length = 0;
};

class MidiRingBuffer
{
public:
    explicit MidiRingBuffer(int capacity = 512)
        : fifo(capacity), items(static_cast<size_t>(capacity))
    {
    }

    void reset() { fifo.reset(); }

    bool push(const uint8_t* rawData, int length)
    {
        if (length <= 0 || length > kMaxMidiBytes)
            return false;

        int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
        fifo.prepareToWrite(1, start1, size1, start2, size2);
        if (size1 == 0)
            return false;

        auto& item = items[static_cast<size_t>(start1)];
        std::memcpy(item.data, rawData, static_cast<size_t>(length));
        item.length = static_cast<uint8_t>(length);
        fifo.finishedWrite(1);
        return true;
    }

    bool pop(MidiEventItem& outItem)
    {
        int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
        fifo.prepareToRead(1, start1, size1, start2, size2);
        if (size1 == 0)
            return false;

        outItem = items[static_cast<size_t>(start1)];
        fifo.finishedRead(1);
        return true;
    }

    int getNumReady() const { return fifo.getNumReady(); }

private:
    juce::AbstractFifo fifo;
    std::vector<MidiEventItem> items;
};

// ==============================================================================
// Lock-Free Timestamped MIDI Ring Buffer (for Capture -> .mid export)
// ==============================================================================
struct TimestampedMidiItem
{
    uint8_t data[kMaxMidiBytes] {};
    uint8_t length = 0;
    int64_t sampleOffset = 0;
};

class TimestampedMidiRingBuffer
{
public:
    explicit TimestampedMidiRingBuffer(int capacity = 2048)
        : fifo(capacity), items(static_cast<size_t>(capacity))
    {
    }

    void reset() { fifo.reset(); }

    bool push(const uint8_t* rawData, int length, int64_t sampleOffset)
    {
        if (length <= 0 || length > kMaxMidiBytes)
            return false;

        int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
        fifo.prepareToWrite(1, start1, size1, start2, size2);
        if (size1 == 0)
            return false;

        auto& item = items[static_cast<size_t>(start1)];
        std::memcpy(item.data, rawData, static_cast<size_t>(length));
        item.length = static_cast<uint8_t>(length);
        item.sampleOffset = sampleOffset;
        fifo.finishedWrite(1);
        return true;
    }

    bool pop(TimestampedMidiItem& outItem)
    {
        int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
        fifo.prepareToRead(1, start1, size1, start2, size2);
        if (size1 == 0)
            return false;

        outItem = items[static_cast<size_t>(start1)];
        fifo.finishedRead(1);
        return true;
    }

private:
    juce::AbstractFifo fifo;
    std::vector<TimestampedMidiItem> items;
};

} // namespace audiolink
