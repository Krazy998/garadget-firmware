#pragma once

#include <cstddef>
#include <cstdint>

#include "../core/timer.h"

namespace garadget {

// Safe, zero-heap, non-blocking MQTT 3.1.1 client for Particle Device OS.
class MqttClient {
public:
    static constexpr size_t kBufferSize = 1280;

    using ConnectCallback = void (*)(void* ctx);
    using MessageCallback = void (*)(const char* topic, const char* payload, size_t payloadLen, bool retained, void* ctx);

    struct Options {
        const char* host = "";
        uint16_t port = 1883;
        uint16_t keepAliveSec = 15;
        const char* clientId = "garadget";
        const char* username = "";
        const char* password = "";
        const char* willTopic = "";
        const char* willPayload = "Offline";
        bool willRetain = true;
    };

    enum class State : uint8_t {
        Disconnected = 0,
        WaitingConnAck,
        Connected,
        WaitingPingResp,
    };

    MqttClient() = default;

    void setCallbacks(ConnectCallback onConnect, MessageCallback onMessage, void* ctx) {
        onConnect_ = onConnect;
        onMessage_ = onMessage;
        cbCtx_ = ctx;
    }

    // Attempts TCP + MQTT CONNECT (non-blocking CONNACK wait).
    bool connect(const Options& opts, uint32_t nowMs);
    void disconnect();
    void invalidateDnsCache();

    // Non-blocking pump: processes incoming bytes, keepalive pings, and timeouts.
    void tick(uint32_t nowMs);

    bool isConnected() const { return state_ == State::Connected || state_ == State::WaitingPingResp; }
    State state() const { return state_; }
    uint8_t lastConnAckCode() const { return lastConnAck_; }

    bool publish(const char* topic, const char* payload, bool retain = false);
    bool publish(const char* topic, const uint8_t* payload, size_t len, bool retain = false);
    bool subscribe(const char* topic, uint8_t qos = 0);

    enum class RxFeedResult : uint8_t {
        NeedMore = 0,
        PacketReady,
        OversizedDropped,
        Malformed,
    };

    // Pure helpers & RX framing/parsing (also unit-testable on host)
    static size_t encodeRemainingLength(uint32_t remLen, uint8_t out[4]);
    static bool parseIpv4(const char* str, uint8_t out[4]);
    static bool parsePublishPayload(uint8_t header, const uint8_t* body, size_t bodyLen,
                                    char* outTopic, size_t topicCap,
                                    char* outPayload, size_t payloadCap,
                                    size_t& outPayloadLen,
                                    uint8_t& outQos, uint16_t& outPacketId,
                                    bool& outTruncated,
                                    bool* outRetained = nullptr);

    RxFeedResult feedRxByte(uint8_t byte, uint32_t nowMs,
                            uint16_t* outOvfPubAckId = nullptr,
                            bool* outSendPubAck = nullptr);
    void resetRx();
    uint8_t rxHeader() const { return rxHeader_; }
    const uint8_t* rxBody() const { return rxBuf_; }
    size_t rxBodyLen() const { return rxPos_; }

private:
    enum class RxStage : uint8_t {
        Header = 0,
        RemLen,
        Body,
    };

    void closeTransport();
    bool sendPacket(uint8_t fixedHeader, const uint8_t* body, size_t bodyLen);
    void pumpIncoming(uint32_t nowMs);
    void handlePacket(uint32_t nowMs);
    void handlePublishPacket(uint8_t header, const uint8_t* body, size_t bodyLen);
    bool sendPing(uint32_t nowMs);
    bool sendPubAck(uint16_t packetId);

    static bool writeUtf8String(uint8_t* buf, size_t cap, size_t& pos, const char* str);

    State state_ = State::Disconnected;
    uint16_t keepAliveSec_ = 15;
    uint16_t nextPacketId_ = 1;
    uint8_t lastConnAck_ = 0;

    Timer activityTimer_;
    Timer responseTimer_;
    Timer rxPacketTimer_;

    RxStage rxStage_ = RxStage::Header;
    uint8_t rxHeader_ = 0;
    uint32_t rxRemLen_ = 0;
    uint32_t rxMult_ = 1;
    size_t rxPos_ = 0;
    bool rxOverflow_ = false;
    uint16_t rxOvfTopicLen_ = 0;
    uint16_t rxOvfPacketId_ = 0;

    uint8_t txBuf_[kBufferSize]{};
    uint8_t rxBuf_[kBufferSize]{};

    ConnectCallback onConnect_ = nullptr;
    MessageCallback onMessage_ = nullptr;
    void* cbCtx_ = nullptr;

    char resolvedHost_[64]{};
    uint8_t resolvedIp_[4]{};
    uint32_t resolvedAtMs_ = 0;
    uint32_t dnsFailAtMs_ = 0;
    bool hasResolvedIp_ = false;
    bool hasDnsFail_ = false;
};

} // namespace garadget
