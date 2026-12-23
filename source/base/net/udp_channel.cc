//
// Aspia Project
// Copyright (C) 2016-2026 Dmitry Chapyshev <dmitry@aspia.ru>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//

#include "base/net/udp_channel.h"

#include <QSocketNotifier>
#include <QTimerEvent>

#include <enet/enet.h>

#include "base/bucket_pool.h"
#include "base/location.h"
#include "base/crypto/datagram_decryptor.h"
#include "base/crypto/datagram_encryptor.h"

#if defined(Q_OS_UNIX)
#include <cerrno>
#endif // defined(Q_OS_UNIX)

namespace {

const quint32 kMaxMessageSize = 5 * 1024 * 1024; // 5 MB
const quint32 kMaxWaitingData = 4 * kMaxMessageSize; // 20 MB
const MilliSeconds kUpdateInterval{ 10 };
const int kMaxPeers = 1;
const int kChannelCount = 255;
const int kPoolReservedSize = 64;
const int kMtu = 1200;

// ENet hot-path allocations (per packet, x64 sizes + 16-byte AllocHeader):
//   ENetPacket:           ~48 bytes  -> 64  total -> bucket[0] (64)
//   ENetAcknowledgement:  ~68 bytes  -> 84  total -> bucket[1] (128)
//   ENetOutgoingCommand:  ~96 bytes  -> 112 total -> bucket[1] (128)
//   ENetIncomingCommand:  ~92 bytes  -> 108 total -> bucket[1] (128)
//   Packet data (MTU):    variable          total -> bucket[2..5]
//   Mid-size messages:    up to 128 KB      total -> bucket[6..11]
//   Reassembly buffers:   up to 1 MB        total -> bucket[12..14]
//
// Per-bucket cache size reflects expected frequency and per-block memory cost:
//   bucket[0] (64):    256 blocks cached    - one allocation per every packet
//   bucket[1] (128):   512 blocks cached    - shared by 3 command/ack types
//   buckets[2..5]:     64 blocks cached     - MTU-sized data buffers
//   mid buckets:       8-16 blocks cached   - moderately hot
//   large buckets:     2-4 blocks cached    - rare, expensive per block
//
// Cold-path allocations (ENetHost ~12KB, ENetPeer[] ~400*N, ENetChannel[] ~76*N) and messages
// larger than 1 MB fall through to std::malloc - too infrequent to justify caching.
constexpr Bucket kENetBuckets[] = {
    { 64,          256 },
    { 128,         512 },
    { 256,          64 },
    { 512,          64 },
    { 1024,         64 },
    { 2048,         64 },
    { 4   * 1024,   16 },
    { 8   * 1024,   16 },
    { 16  * 1024,   16 },
    { 32  * 1024,    8 },
    { 64  * 1024,    8 },
    { 128 * 1024,    8 },
    { 256 * 1024,    4 },
    { 512 * 1024,    4 },
    { 1024 * 1024,   2 },
};

using ENetPool = BucketPool<std::size(kENetBuckets)>;
thread_local ENetPool tls_enet_pool(kENetBuckets);

//--------------------------------------------------------------------------------------------------
int calculateSpeed(int last_speed, MilliSeconds duration, qint64 bytes)
{
    static const double kAlpha = 0.1;
    const qint64 ms = duration.count();
    if (ms <= 0)
        return last_speed;
    return int((kAlpha * ((1000.0 / double(ms)) * double(bytes))) + ((1.0 - kAlpha) * double(last_speed)));
}

//--------------------------------------------------------------------------------------------------
ENetHost* createHost(const ENetAddress* address)
{
    ENetHost* host = enet_host_create(address, kMaxPeers, kChannelCount, 0, 0);
    if (host)
    {
        host->mtu = kMtu;

        // Both limits default to 32 MB in ENet, way above the application one. The size announced by
        // a peer is checked against maximumPacketSize before the reassembly buffer is allocated, so
        // without this the peer could make the process hold 32 MB with a single fragment.
        host->maximumPacketSize = kMaxMessageSize;

        // ENet compares the counter before adding the incoming data, so the real peak is one more
        // message on top. What is left is the slack for bursts between calls to enet_host_service.
        host->maximumWaitingData = kMaxWaitingData;
    }
    return host;
}

//--------------------------------------------------------------------------------------------------
void initializeEnetWithPool()
{
    static struct Initializer
    {
        Initializer()
        {
            ENetCallbacks callbacks;
            callbacks.malloc = [](size_t size) { return tls_enet_pool.allocate(size); };
            callbacks.free = [](void* memory) { tls_enet_pool.deallocate(memory); };
            callbacks.no_memory = []() { LOG(FATAL) << "ENet: out of memory"; };

            int ret = enet_initialize_with_callbacks(ENET_VERSION, &callbacks);
            CHECK(ret == 0) << "Failed to initialize ENet with custom allocator";
        }
        ~Initializer() { enet_deinitialize(); }
    } initializer;
}

//--------------------------------------------------------------------------------------------------
bool isNetworkInterruption(SystemError::Code error_code)
{
    switch (error_code)
    {
#if defined(Q_OS_WINDOWS)
        case WSAEADDRNOTAVAIL:
        case WSAENETDOWN:
        case WSAENETUNREACH:
        case WSAEHOSTDOWN:
        case WSAEHOSTUNREACH:
#elif defined(Q_OS_UNIX)
        case EADDRNOTAVAIL:
        case ENETDOWN:
        case ENETUNREACH:
        case EHOSTDOWN:
        case EHOSTUNREACH:
#endif
            return true;
        default:
            return false;
    }
}

} // namespace

//--------------------------------------------------------------------------------------------------
UdpChannel::UdpChannel(QObject* parent)
    : QObject(parent),
      notifier_(new QSocketNotifier(QSocketNotifier::Read, this))
{
    initializeEnetWithPool();
    connect(notifier_, &QSocketNotifier::activated, this, &UdpChannel::processEvents);
}

//--------------------------------------------------------------------------------------------------
UdpChannel::~UdpChannel()
{
    close();
}

//--------------------------------------------------------------------------------------------------
// static
QString UdpChannel::methodToString(UdpMethod method)
{
    switch (method)
    {
        case UdpMethod::DIRECT: return "Direct";
        case UdpMethod::GATEWAY_HOST: return "Gateway (host)";
        case UdpMethod::GATEWAY_CLIENT: return "Gateway (client)";
        case UdpMethod::HOLE_PUNCHING: return "Hole punching";
        default: return "Disabled";
    }
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::bind(qintptr socket)
{
    if (host_ || mode_ != Mode::UNKNOWN)
        return;

    if (socket == -1)
    {
        onErrorOccurred(FROM_HERE);
        return;
    }

    mode_ = Mode::READY_SOCKET;

    ENetAddress fake_address;
    fake_address.host = ENET_HOST_ANY;
    fake_address.port = 0;

    host_.reset(createHost(&fake_address));
    if (!host_)
    {
        CLOG(ERROR) << "Unable to create ENet host";
        onErrorOccurred(FROM_HERE);
        return;
    }

    enet_socket_destroy(host_->socket);
    host_->socket = socket;

    ENetAddress address;
    if (enet_socket_get_address(socket, &address) < 0)
    {
        CLOG(ERROR) << "Unable to get socket address";
        onErrorOccurred(FROM_HERE);
        return;
    }

    host_->address = address;

    start();
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::bind(quint16* port)
{
    DCHECK(port);

    if (host_ || mode_ != Mode::UNKNOWN)
        return;

    mode_ = Mode::BIND;

    ENetAddress address;
    address.host = ENET_HOST_ANY;
    address.port = *port;

    host_.reset(createHost(&address));
    if (!host_)
    {
        CLOG(ERROR) << "Unable to create ENet host on port" << *port;
        onErrorOccurred(FROM_HERE);
        return;
    }

    if (!*port)
    {
        // Retrieve the actual port assigned by the OS.
        ENetAddress bound_address;
        if (enet_socket_get_address(host_->socket, &bound_address) != 0)
        {
            CLOG(ERROR) << "Unable to get bound port";
            onErrorOccurred(FROM_HERE);
            return;
        }

        *port = bound_address.port;
    }

    start();
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::connectTo(const QString& address, quint16 port)
{
    if (host_ || mode_ != Mode::UNKNOWN)
        return;

    mode_ = Mode::CONNECT;

    host_.reset(createHost(nullptr));
    if (!host_)
    {
        CLOG(ERROR) << "Failed to create ENet host";
        onErrorOccurred(FROM_HERE);
        return;
    }

    ENetAddress enet_address;
    enet_address.port = port;

    // A numeric address only. All the callers pass an IP anyway.
    if (enet_address_set_host_ip(&enet_address, address.toLocal8Bit().constData()) != 0)
    {
        CLOG(ERROR) << "Invalid address:" << address;
        onErrorOccurred(FROM_HERE);
        return;
    }

    peer_.reset(enet_host_connect(host_.get(), &enet_address, kChannelCount, 0));
    if (!peer_)
    {
        CLOG(ERROR) << "Failed to initiate ENet connection";
        onErrorOccurred(FROM_HERE);
        return;
    }

    enet_host_flush(host_.get());
    start();
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::connectTo(qintptr socket, const QString& address, quint16 port)
{
    if (host_ || mode_ != Mode::UNKNOWN)
        return;

    if (socket == -1)
    {
        onErrorOccurred(FROM_HERE);
        return;
    }

    mode_ = Mode::READY_SOCKET;

    ENetAddress fake_address;
    fake_address.host = ENET_HOST_ANY;
    fake_address.port = 0;

    host_.reset(createHost(&fake_address));
    if (!host_)
    {
        CLOG(ERROR) << "Unable to create ENet host";
        onErrorOccurred(FROM_HERE);
        return;
    }

    enet_socket_destroy(host_->socket);
    host_->socket = socket;

    ENetAddress bound_address;
    if (enet_socket_get_address(socket, &bound_address) < 0)
    {
        CLOG(ERROR) << "Unable to get socket address";
        onErrorOccurred(FROM_HERE);
        return;
    }

    host_->address = bound_address;

    ENetAddress enet_address;
    enet_address.port = port;

    // A numeric address only, see the comment in connectTo() above.
    if (enet_address_set_host_ip(&enet_address, address.toLocal8Bit().constData()) != 0)
    {
        CLOG(ERROR) << "Invalid address:" << address;
        onErrorOccurred(FROM_HERE);
        return;
    }

    // Send punch hole packets to the peer's external address to open our NAT for return traffic.
    // This is essential for UDP hole punching: both sides must send packets to each other's
    // external address so that both NATs create mappings allowing the traffic through.
    sendPunchHole(enet_address);

    CLOG(INFO) << "Initiating ENet connection to peer:" << address << ":" << port;

    // ENet retries CONNECT automatically, so even if the peer's NAT hasn't opened yet,
    // subsequent attempts will succeed after the peer sends its punch hole packets.
    peer_.reset(enet_host_connect(host_.get(), &enet_address, kChannelCount, 0));
    if (!peer_)
    {
        CLOG(ERROR) << "Failed to initiate ENet connection";
        onErrorOccurred(FROM_HERE);
        return;
    }

    enet_host_flush(host_.get());
    start();
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::setPeerAddress(const QString& address, quint16 port)
{
    if (!host_)
    {
        CLOG(ERROR) << "Host not created";
        return;
    }

    ENetAddress enet_address;
    enet_address.port = port;

    // A numeric address only, see the comment in connectTo().
    if (enet_address_set_host_ip(&enet_address, address.toLocal8Bit().constData()) != 0)
    {
        CLOG(ERROR) << "Invalid peer address:" << address;
        return;
    }

    sendPunchHole(enet_address);
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::send(quint8 channel_id, const QByteArray& buffer)
{
    if (!host_ || !peer_)
    {
        CLOG(ERROR) << "Attempt to send a message on a closed channel";
        return;
    }

    if (!encryptor_)
    {
        onErrorOccurred(FROM_HERE);
        return;
    }

    qint64 target_data_size = encryptor_->encryptedDataSize(buffer.size());
    qint64 target_packet_size = static_cast<qint64>(sizeof(Header)) + target_data_size;
    if (target_packet_size > kMaxMessageSize)
    {
        CLOG(ERROR) << "Too big outgoing message:" << target_packet_size;
        onErrorOccurred(FROM_HERE);
        return;
    }

    ScopedENetPacket packet = acquirePacket(target_packet_size, ENET_PACKET_FLAG_RELIABLE);
    if (!packet)
    {
        onErrorOccurred(FROM_HERE);
        return;
    }

    ++send_counter_;

    Header header;
    memset(&header, 0, sizeof(Header));

    header.counter = send_counter_;
    header.type = USER_DATA;

    memcpy(packet->data, &header, sizeof(Header));

    if (!encryptor_->encrypt(send_counter_, buffer.constData(), buffer.size(), &header, sizeof(Header),
                             packet->data + sizeof(Header)))
    {
        CLOG(ERROR) << "Failed to encrypt outgoing message";
        onErrorOccurred(FROM_HERE);
        return;
    }

    addTxBytes(packet->dataLength);

    packet->userData = this;
    packet->freeCallback = [](ENetPacket* packet)
    {
        reinterpret_cast<UdpChannel*>(packet->userData)->releasePacket(packet);
    };

    if (enet_peer_send(peer_.get(), channel_id, packet.get()) != 0)
    {
        CLOG(ERROR) << "enet_peer_send failed";
        onErrorOccurred(FROM_HERE);
        packet.reset();
        return;
    }

    packet.release();
    enet_host_flush(host_.get());
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::setPaused(bool enable)
{
    if (paused_ == enable)
        return;

    paused_ = enable;
    if (paused_)
        return;

    while (!paused_ && !read_pending_.empty())
    {
        auto task = std::move(read_pending_.front());
        read_pending_.pop_front();

        onMessageReceived(task.first, std::move(task.second));

        if (!host_)
            return;
    }
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::setWindowSize(qint64 bytes)
{
    window_size_ = bytes;
    applyWindowSize();
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::setEncryptor(std::unique_ptr<DatagramEncryptor> encryptor)
{
    encryptor_ = std::move(encryptor);
    onReadyCheck();
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::setDecryptor(std::unique_ptr<DatagramDecryptor> decryptor)
{
    decryptor_ = std::move(decryptor);
    onReadyCheck();
}

//--------------------------------------------------------------------------------------------------
qint64 UdpChannel::pendingBytes() const
{
    return total_tx_ - transmittedBytes();
}

//--------------------------------------------------------------------------------------------------
int UdpChannel::speedRx()
{
    TimePoint current_time = Clock::now();
    MilliSeconds duration = DurationCast<MilliSeconds>(current_time - begin_time_rx_);

    speed_rx_ = calculateSpeed(speed_rx_, duration, bytes_rx_);
    begin_time_rx_ = current_time;
    bytes_rx_ = 0;

    return speed_rx_;
}

//--------------------------------------------------------------------------------------------------
int UdpChannel::speedTx()
{
    TimePoint current_time = Clock::now();
    MilliSeconds duration = DurationCast<MilliSeconds>(current_time - begin_time_tx_);

    speed_tx_ = calculateSpeed(speed_tx_, duration, bytes_tx_);
    begin_time_tx_ = current_time;
    bytes_tx_ = 0;

    return speed_tx_;
}

//--------------------------------------------------------------------------------------------------
int UdpChannel::roundTripTime() const
{
    if (!peer_ || !connected_)
        return 0;

    return static_cast<int>(peer_->roundTripTime);
}

//--------------------------------------------------------------------------------------------------
int UdpChannel::lowestRoundTripTime() const
{
    if (!peer_ || !connected_)
        return 0;

    return static_cast<int>(std::min(peer_->lastRoundTripTime, peer_->lowestRoundTripTime));
}

//--------------------------------------------------------------------------------------------------
qint64 UdpChannel::transmittedBytes() const
{
    if (!peer_)
        return 0;

    return static_cast<qint64>(peer_->firstSentBytes);
}

//--------------------------------------------------------------------------------------------------
qint64 UdpChannel::acknowledgedBytes() const
{
    if (!peer_)
        return 0;

    return static_cast<qint64>(peer_->acknowledgedBytes);
}

//--------------------------------------------------------------------------------------------------
qint64 UdpChannel::inFlightBytes() const
{
    if (!peer_)
        return 0;

    return static_cast<qint64>(peer_->reliableDataInTransit);
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::logStatistics() const
{
    if (!peer_ || !connected_)
        return;

    CLOG(INFO) << "RTT:" << peer_->roundTripTime << "+-" << peer_->roundTripTimeVariance
               << "ms in transit:" << peer_->reliableDataInTransit << "pending:" << pendingBytes()
               << "window:" << peer_->windowSize << "sent:" << peer_->packetsSent << "lost:"
               << peer_->packetsLost << "throttle:" << peer_->packetThrottle;
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::timerEvent(QTimerEvent* event)
{
    if (event->timerId() == update_timer_id_)
        processEvents();
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::start()
{
    update_timer_id_ = startTimer(kUpdateInterval, Qt::PreciseTimer);
    notifier_->setSocket(host_->socket);
    notifier_->setEnabled(true);
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::close()
{
    if (update_timer_id_ != 0)
    {
        killTimer(update_timer_id_);
        update_timer_id_ = 0;
    }
    notifier_->setEnabled(false);

    if (peer_ && peer_->state == ENET_PEER_STATE_CONNECTED)
    {
        const MilliSeconds kDisconnectTimeout{ 200 };

        enet_peer_disconnect(peer_.get(), 0);

        const TimePoint deadline = Clock::now() + kDisconnectTimeout;

        // ENet resends only when the service returns from waiting.
        while (Clock::now() < deadline)
        {
            ENetEvent event;
            const enet_uint32 wait_time = static_cast<enet_uint32>(kUpdateInterval.count());

            if (enet_host_service(host_.get(), &event, wait_time) < 0 ||
                event.type == ENET_EVENT_TYPE_DISCONNECT)
            {
                break;
            }

            if (event.type == ENET_EVENT_TYPE_RECEIVE)
                enet_packet_destroy(event.packet);
        }
    }

    peer_.reset();
    host_.reset();
    packet_pool_.clear();
    read_pending_.clear();
    connected_ = false;
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::sendPunchHole(const ENetAddress& address)
{
    static const char kData[] = "PUNCH_HOLE_PACKET";
    static const int kCount = 5;

    ENetBuffer buffer;
    buffer.data = const_cast<char*>(kData);
    buffer.dataLength = sizeof(kData);

    for (int i = 0; i < kCount; ++i)
        enet_socket_send(host_->socket, &address, &buffer, 1);
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::processEvents()
{
    if (!host_)
        return;

    ENetEvent event;
    int result;

    while ((result = enet_host_service(host_.get(), &event, 0)) > 0)
    {
        switch (event.type)
        {
            case ENET_EVENT_TYPE_CONNECT:
            {
                CLOG(INFO) << "Peer connected";
                if (!peer_)
                    peer_.reset(event.peer);

                const int kSocketBufferSize = 2 * 1024 * 1024;

                // Should improve resilience to traffic spikes.
                enet_socket_set_option(host_->socket, ENET_SOCKOPT_SNDBUF, kSocketBufferSize);
                enet_socket_set_option(host_->socket, ENET_SOCKOPT_RCVBUF, kSocketBufferSize);

                const enet_uint32 kPeerTimeout = 45000;
                enet_peer_timeout(peer_.get(), ENET_PEER_TIMEOUT_LIMIT, kPeerTimeout, kPeerTimeout);

                // The throttle of ENet shrinks the window for reliable data down to one packet when
                // the RTT grows. The delivered rate then shows that window instead of the path, and
                // the session controls its rate by the delivered one, so the window stays at its full
                // size.
                enet_peer_throttle_configure(peer_.get(), ENET_PEER_PACKET_THROTTLE_INTERVAL,
                                             ENET_PEER_PACKET_THROTTLE_ACCELERATION, 0);

                connected_ = true;
                onReadyCheck();

                if (!host_)
                    return;
            }
            break;

            case ENET_EVENT_TYPE_RECEIVE:
            {
                onMessageReceived(event.channelID, ScopedENetPacket(event.packet));
                // Host was destroyed during parseMessages (error path).
                if (!host_)
                    return;
            }
            break;

            case ENET_EVENT_TYPE_DISCONNECT:
                onErrorOccurred(FROM_HERE);
                return;

            case ENET_EVENT_TYPE_NONE:
                break;
        }
    }

    if (result < 0)
    {
        SystemError error = SystemError::last();

        if (!connected_ || !isNetworkInterruption(error.code()))
        {
            CLOG(ERROR) << "enet_host_service failed:" << error.toString();
            onErrorOccurred(FROM_HERE);
            return;
        }

        if (socket_error_time_ == TimePoint())
        {
            CLOG(WARNING) << "Network is interrupted:" << error.toString();
            socket_error_time_ = Clock::now();
            host_->totalSentPackets = 0;
        }
    }

    if (socket_error_time_ != TimePoint())
    {
        // The network of a connected channel may be interrupted for a while, for example when its
        // adapter restarts. The channel is closed only if no datagram is sent within the timeout.
        const Seconds kSocketErrorTimeout{ 10 };
        MilliSeconds duration = DurationCast<MilliSeconds>(Clock::now() - socket_error_time_);

        if (result >= 0 && host_->totalSentPackets)
        {
            CLOG(INFO) << "Network is restored in" << duration.count() << "ms";
            socket_error_time_ = TimePoint();
        }
        else if (duration >= kSocketErrorTimeout)
        {
            onErrorOccurred(FROM_HERE);
            return;
        }
    }

    applyWindowSize();
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::onErrorOccurred(const Location& location)
{
    CLOG(ERROR) << "Error occurred from" << location.toString();
    close();
    emit sig_errorOccurred();
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::onMessageReceived(quint8 channel_id, ScopedENetPacket packet)
{
    if (paused_)
    {
        read_pending_.emplace_back(channel_id, std::move(packet));
        return;
    }

    if (!decryptor_)
    {
        onErrorOccurred(FROM_HERE);
        return;
    }

    // Reject pathological sizes before touching the header. The minimum valid payload is
    // header + AEAD tag (16 bytes). The datagram is only dropped: the transport is not
    // authenticated, so anyone who reached the bound port could otherwise close the channel.
    static const qint64 kMinMessageSize = sizeof(Header) + 16;
    if (packet->dataLength < kMinMessageSize || packet->dataLength > kMaxMessageSize)
    {
        CLOG(WARNING) << "Dropped incoming message with bad size:" << packet->dataLength;
        return;
    }

    addRxBytes(packet->dataLength);

    Header header;
    memcpy(&header, packet->data, sizeof(Header));

    // Read-only replay check: rejects obvious replays/too-old without mutating the window.
    // The window is committed only after authentication succeeds.
    if (!replay_window_.precheck(header.counter))
    {
        CLOG(WARNING) << "Dropped replayed or too-old packet with counter:" << header.counter;
        return;
    }

    qint64 size = decryptor_->decryptedDataSize(packet->dataLength - sizeof(Header));
    if (decrypt_buffer_.capacity() < size)
        decrypt_buffer_.reserve(size);

    decrypt_buffer_.resize(size);

    if (!decryptor_->decrypt(header.counter, packet->data + sizeof(Header),
        packet->dataLength - sizeof(Header), &header, sizeof(Header), decrypt_buffer_.data()))
    {
        CLOG(WARNING) << "Failed to decrypt incoming message (counter:" << header.counter << ")";
        return;
    }

    // Authentication passed - now it is safe to advance the replay window.
    replay_window_.commit(header.counter);

    if (header.type == USER_DATA)
        emit sig_messageReceived(channel_id, decrypt_buffer_);
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::onReadyCheck()
{
    if (!connected_ || !encryptor_ || !decryptor_)
        return;

    CLOG(INFO) << "UDP channel is ready";
    emit sig_ready();
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::applyWindowSize()
{
    if (!peer_ || !connected_ || !window_size_)
        return;

    const enet_uint32 window_size = static_cast<enet_uint32>(std::clamp<qint64>(
        window_size_, ENET_PROTOCOL_MINIMUM_WINDOW_SIZE, ENET_PROTOCOL_MAXIMUM_WINDOW_SIZE));

    if (peer_->windowSize != window_size)
        peer_->windowSize = window_size;
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::addTxBytes(qint64 bytes_count)
{
    bytes_tx_ += bytes_count;
    total_tx_ += bytes_count;
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::addRxBytes(qint64 bytes_count)
{
    bytes_rx_ += bytes_count;
    total_rx_ += bytes_count;
}

//--------------------------------------------------------------------------------------------------
UdpChannel::ScopedENetPacket UdpChannel::acquirePacket(qint64 size, quint32 flags)
{
    if (!packet_pool_.empty())
    {
        ScopedENetPacket packet = std::move(packet_pool_.front());
        packet_pool_.pop_front();

        enet_packet_resize(packet.get(), size);
        packet->flags = flags;

        return packet;
    }

    ScopedENetPacket packet(enet_packet_create(nullptr, size, flags));
    if (!packet)
    {
        CLOG(ERROR) << "Failed to create ENet packet";
        return nullptr;
    }

    return packet;
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::releasePacket(ENetPacket* release_packet)
{
    if (packet_pool_.size() >= kPoolReservedSize)
        return;

    // Create a new packet without allocating memory with using the data of the released packet.
    ScopedENetPacket packet(enet_packet_create(
        release_packet->data, release_packet->dataLength, ENET_PACKET_FLAG_NO_ALLOCATE));
    if (!packet)
        return;

    // Remove the flags, now the new packet owns the data.
    packet->flags = 0;

    // Old packet no longer contains data.
    release_packet->data = nullptr;
    release_packet->dataLength = 0;

    packet_pool_.emplace_back(std::move(packet));
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::ENetHostDeleter::operator()(ENetHost* host) const noexcept
{
    if (host)
        enet_host_destroy(host);
}

void UdpChannel::ENetPeerDeleter::operator()(ENetPeer* peer) const noexcept
{
    if (peer)
        enet_peer_reset(peer);
}

//--------------------------------------------------------------------------------------------------
void UdpChannel::ENetPacketDeleter::operator()(ENetPacket* packet) const noexcept
{
    if (packet)
        enet_packet_destroy(packet);
}
