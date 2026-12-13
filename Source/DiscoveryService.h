#pragma once

#include <juce_core/juce_core.h>
#include "Protocol.h"
#include <array>
#include <cstring>
#include <map>
#include <vector>

namespace audiolink
{

struct DiscoveredPeer
{
    juce::String ip;
    juce::String hostName;
    int channel = 1;
    PluginMode mode = PluginMode::InstrumentLink;
    double lastSeenMs = 0.0;
};

// ==============================================================================
// Process-wide Discovery & Auto-Reply Registry (used via SharedResourcePointer)
// ==============================================================================
class DiscoveryService : private juce::Thread
{
public:
    DiscoveryService()
        : juce::Thread("AudioLinkDiscovery")
    {
        localHostName = juce::SystemStats::getComputerName().substring(0, 31);
        startThread(juce::Thread::Priority::low);
    }

    ~DiscoveryService() override
    {
        signalThreadShouldExit();
        stopThread(500);
    }

    // Called by any plugin instance when it receives a direct UDP packet (e.g. MIDI)
    // so companion instances on the same Channel can Auto-Reply without manual IP setup.
    void recordActivePeerForChannel(int channel1To16, const juce::String& senderIp)
    {
        if (senderIp.isEmpty())
            return;

        const int idx = juce::jlimit(1, 16, channel1To16) - 1;
        const juce::ScopedLock sl(lock);
        autoReplyIps[static_cast<size_t>(idx)] = senderIp;
        autoReplyTimes[static_cast<size_t>(idx)] = juce::Time::getMillisecondCounterHiRes();
    }

    // Broadcast this plugin instance's presence so other DAWs/machines discover it
    void broadcastPresence(uint32_t instanceId, int channel1To16, PluginMode mode)
    {
        BeaconPacket pkt;
        pkt.magic = kMagic;
        pkt.type = static_cast<uint8_t>(PacketType::Beacon);
        pkt.channel = static_cast<uint8_t>(juce::jlimit(1, 16, channel1To16));
        pkt.mode = static_cast<uint8_t>(static_cast<int>(mode));
        pkt.instanceId = instanceId;

        auto utf8 = localHostName.toRawUTF8();
        std::strncpy(pkt.hostName, utf8, sizeof(pkt.hostName) - 1);

        const juce::ScopedLock sl(txLock);
        if (!txSocketBound)
        {
            txSocket.setEnablePortReuse(true);
            txSocket.bindToPort(0);
            txSocketBound = true;
        }

        // Send to LAN broadcast & localhost loopback
        txSocket.write("255.255.255.255", kDiscoveryPort, &pkt, static_cast<int>(sizeof(pkt)));
        txSocket.write("127.0.0.1", kDiscoveryPort, &pkt, static_cast<int>(sizeof(pkt)));
    }

    // Resolve "Auto" target IP for a sender on a given channel
    juce::String resolveAutoTargetIp(int channel1To16, PluginMode myMode, uint32_t myInstanceId) const
    {
        const double now = juce::Time::getMillisecondCounterHiRes();
        const int idx = juce::jlimit(1, 16, channel1To16) - 1;

        const juce::ScopedLock sl(lock);

        // 1. Highest priority: an active peer that recently sent us MIDI/Audio on this Channel
        if (autoReplyIps[static_cast<size_t>(idx)].isNotEmpty()
            && (now - autoReplyTimes[static_cast<size_t>(idx)]) < 15000.0)
        {
            return autoReplyIps[static_cast<size_t>(idx)];
        }

        // 2. Next priority: a discovered peer on the same Channel with a complementary mode
        const bool iWantAudioReceiver = (myMode == PluginMode::SendAudio || myMode == PluginMode::SendAudioMidi);
        const bool iWantMidiReceiver  = (myMode == PluginMode::InstrumentLink || myMode == PluginMode::SendAudioMidi);

        for (const auto& kv : peers)
        {
            if (kv.first == myInstanceId)
                continue;

            const auto& p = kv.second;
            if ((now - p.lastSeenMs) > 5000.0 || p.channel != channel1To16)
                continue;

            const bool peerReceivesAudio = (p.mode == PluginMode::InstrumentLink || p.mode == PluginMode::ReceiveAudio);
            const bool peerReceivesMidi  = (p.mode == PluginMode::ReceiveMidi);

            if ((iWantAudioReceiver && peerReceivesAudio) || (iWantMidiReceiver && peerReceivesMidi))
                return p.ip;
        }

        // 3. Fallback to localhost
        return "127.0.0.1";
    }

    std::vector<DiscoveredPeer> getOnlinePeers(uint32_t excludeInstanceId) const
    {
        const double now = juce::Time::getMillisecondCounterHiRes();
        std::vector<DiscoveredPeer> result;

        const juce::ScopedLock sl(lock);
        for (const auto& kv : peers)
        {
            if (kv.first == excludeInstanceId)
                continue;
            if ((now - kv.second.lastSeenMs) <= 5000.0)
                result.push_back(kv.second);
        }
        return result;
    }

private:
    void run() override
    {
        juce::DatagramSocket rxSocket(true);
        rxSocket.setEnablePortReuse(true);
        const bool bound = rxSocket.bindToPort(kDiscoveryPort);

        BeaconPacket pkt;
        while (!threadShouldExit())
        {
            if (bound && rxSocket.waitUntilReady(true, 100) > 0)
            {
                juce::String senderIp;
                int senderPort = 0;
                const int bytes = rxSocket.read(&pkt, static_cast<int>(sizeof(pkt)), false, senderIp, senderPort);
                if (bytes == static_cast<int>(sizeof(BeaconPacket))
                    && pkt.magic == kMagic
                    && pkt.type == static_cast<uint8_t>(PacketType::Beacon))
                {
                    pkt.hostName[sizeof(pkt.hostName) - 1] = '\0';
                    DiscoveredPeer peer;
                    peer.ip = senderIp.isEmpty() ? "127.0.0.1" : senderIp;
                    peer.hostName = juce::String::fromUTF8(pkt.hostName);
                    peer.channel = juce::jlimit(1, 16, static_cast<int>(pkt.channel));
                    peer.mode = static_cast<PluginMode>(pkt.mode);
                    peer.lastSeenMs = juce::Time::getMillisecondCounterHiRes();

                    const juce::ScopedLock sl(lock);
                    peers[pkt.instanceId] = peer;
                }
            }
            else if (!bound)
            {
                juce::Thread::sleep(250);
            }
        }
    }

    juce::String localHostName;
    mutable juce::CriticalSection lock;
    std::map<uint32_t, DiscoveredPeer> peers;
    std::array<juce::String, 16> autoReplyIps;
    std::array<double, 16> autoReplyTimes {};

    juce::CriticalSection txLock;
    juce::DatagramSocket txSocket { false };
    bool txSocketBound = false;
};

} // namespace audiolink
