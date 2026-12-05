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

#include "base/peer/authenticator.h"

#include <QByteArrayView>
#include <QChar>
#include <QString>
#include <QTimer>

#include "base/location.h"
#include "base/logging.h"
#include "base/serialization.h"
#include "base/string_util.h"
#include "base/time_types.h"
#include "base/crypto/secure_byte_array.h"
#include "proto/key_exchange.h"

namespace {

constexpr Minutes kTimeout{ 1 };

constexpr size_t kMaxOsNameLength = 64;
constexpr size_t kMaxComputerNameLength = 64;
constexpr size_t kMaxArchLength = 32;
constexpr size_t kMaxDisplayNameLength = 64;
constexpr quint32 kMaxVersionComponent = 999;

volatile auto g_errorCodeType = qRegisterMetaType<Authenticator::ErrorCode>();

//--------------------------------------------------------------------------------------------------
bool isPrintableChar(char32_t text_char)
{
    return QChar::isPrint(text_char);
}

//--------------------------------------------------------------------------------------------------
bool isValidComputerNameChar(char32_t name_char)
{
    if (QChar::isLetterOrNumber(name_char))
        return true;

    if (name_char == '.' ||
        name_char == '-' ||
        name_char == '_' ||
        name_char == '+' ||
        name_char == '(' ||
        name_char == ')' ||
        name_char == ' ')
    {
        return true;
    }

    return false;
}

//--------------------------------------------------------------------------------------------------
bool isValidArchChar(char32_t arch_char)
{
    if (arch_char >= 'a' && arch_char <= 'z')
        return true;

    if (arch_char >= 'A' && arch_char <= 'Z')
        return true;

    if (arch_char >= '0' && arch_char <= '9')
        return true;

    if (arch_char == '.' || arch_char == '_' || arch_char == '-')
        return true;

    return false;
}

//--------------------------------------------------------------------------------------------------
bool isValidText(std::string_view text, bool (*is_valid_char)(char32_t))
{
    QByteArrayView bytes(text.data(), static_cast<qsizetype>(text.size()));
    if (!bytes.isValidUtf8())
        return false;

    const QList<uint> characters = QString::fromUtf8(bytes).toUcs4();
    for (uint character : std::as_const(characters))
    {
        if (!is_valid_char(static_cast<char32_t>(character)))
            return false;
    }

    return true;
}

} // namespace

//--------------------------------------------------------------------------------------------------
// static
const proto::key_exchange::HandshakeVersion Authenticator::kCurrentHandshakeVersion =
    proto::key_exchange::HANDSHAKE_VERSION_1;

//--------------------------------------------------------------------------------------------------
Authenticator::Authenticator(QObject* parent)
    : QObject(parent),
      minimum_handshake_version_(kCurrentHandshakeVersion),
      encryption_(proto::key_exchange::ENCRYPTION_UNKNOWN),
      identify_(proto::key_exchange::IDENTIFY_SRP),
      handshake_version_(proto::key_exchange::HANDSHAKE_VERSION_0),
      transcript_hash_(GenericHash::SHA256),
      timer_(new QTimer(this))
{
    CLOG(TRACE) << "Ctor";

    timer_->setSingleShot(true);
    connect(timer_, &QTimer::timeout, this, [this]()
    {
        finish(FROM_HERE, ErrorCode::UNKNOWN_ERROR);
    });
}

//--------------------------------------------------------------------------------------------------
Authenticator::~Authenticator()
{
    CLOG(TRACE) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void Authenticator::setMinimumHandshakeVersion(proto::key_exchange::HandshakeVersion version)
{
    CLOG(TRACE) << "Minimum handshake version:" << version;
    minimum_handshake_version_ = version;
}

//--------------------------------------------------------------------------------------------------
void Authenticator::start()
{
    if (state() != State::STOPPED)
    {
        CLOG(ERROR) << "Trying to start an already running authenticator";
        return;
    }

    state_ = State::PENDING;

    // If authentication does not complete within the specified time interval, an error will be
    // raised.
    timer_->start(kTimeout);

    if (onStarted())
        CLOG(TRACE) << "Authentication started";
    else
        CLOG(ERROR) << "Unable to start authentication";
}

//--------------------------------------------------------------------------------------------------
SecureByteArray Authenticator::sessionKey(Direction direction) const
{
    if (!key_ready_)
        return SecureByteArray();

    GenericHash hash(transcript_hash_.type());
    hash.addData(transcript_hash_.result());
    hash.addData(keyLabel(direction));

    return SecureByteArray(hash.result());
}

//--------------------------------------------------------------------------------------------------
const QByteArray& Authenticator::iv(Direction direction) const
{
    return direction == Direction::ENCRYPT ? encrypt_iv_ : decrypt_iv_;
}

//--------------------------------------------------------------------------------------------------
void Authenticator::onIncomingMessage(const QByteArray& data)
{
    if (state() != State::PENDING)
        return;
    onReceived(data);
}

//--------------------------------------------------------------------------------------------------
void Authenticator::appendTranscript(const QByteArray& data)
{
    transcript_hash_.addData(data);
}

//--------------------------------------------------------------------------------------------------
void Authenticator::setSessionKeyReady()
{
    key_ready_ = true;
    emit sig_keyChanged();
}

//--------------------------------------------------------------------------------------------------
QByteArray Authenticator::srpProof(std::string_view A, const SecureByteArray& srp_key) const
{
    GenericHash hash(transcript_hash_.type());
    hash.addData(transcript_hash_.result());
    hash.addData(A);
    hash.addData(srp_key);
    hash.addData(QByteArrayLiteral("aspia/v1/srp-proof"));

    return hash.result();
}

//--------------------------------------------------------------------------------------------------
// static
QByteArray Authenticator::mlkemPublicKeyHash(const QByteArray& public_key, const QByteArray& client_hello_iv)
{
    GenericHash hash(GenericHash::SHA256);
    hash.addData(public_key);
    hash.addData(client_hello_iv);
    return hash.result();
}

//--------------------------------------------------------------------------------------------------
void Authenticator::finish(const Location& location, ErrorCode error_code)
{
    timer_->stop();

    if (error_code == ErrorCode::SUCCESS)
        state_ = State::SUCCESS;
    else
        state_ = State::FAILED;

    CLOG(TRACE) << "Authenticator finished:" << error_code << "(" << location << ")";
    emit sig_finished(error_code);
}

//--------------------------------------------------------------------------------------------------
bool Authenticator::setPeerVersion(const proto::peer::Version& version)
{
    if (version.major() > kMaxVersionComponent || version.minor() > kMaxVersionComponent ||
        version.patch() > kMaxVersionComponent)
    {
        CLOG(ERROR) << "Invalid peer version:" << version.major() << version.minor()
                    << version.patch();
        return false;
    }

    QVersionNumber peer_version = parse(version);
    if (peer_version.normalized().isNull())
    {
        CLOG(ERROR) << "Empty peer version";
        return false;
    }

    CLOG(TRACE) << "Version changed from" << peer_version_ << "to" << peer_version;
    peer_version_ = peer_version;
    return true;
}

//--------------------------------------------------------------------------------------------------
bool Authenticator::setPeerOsName(std::string_view name)
{
    if (strTrimmed(name).empty() || name.size() > kMaxOsNameLength || !isValidText(name, isPrintableChar))
    {
        CLOG(ERROR) << "Invalid peer OS name (size:" << name.size() << ")";
        return false;
    }

    peer_os_name_ = name;
    return true;
}

//--------------------------------------------------------------------------------------------------
bool Authenticator::setPeerComputerName(std::string_view name)
{
    if (strTrimmed(name).empty() || name.size() > kMaxComputerNameLength ||
        !isValidText(name, isValidComputerNameChar))
    {
        CLOG(ERROR) << "Invalid peer computer name (size:" << name.size() << ")";
        return false;
    }

    peer_computer_name_ = name;
    return true;
}

//--------------------------------------------------------------------------------------------------
bool Authenticator::setPeerArch(std::string_view arch)
{
    if (arch.empty() || arch.size() > kMaxArchLength || !isValidText(arch, isValidArchChar))
    {
        CLOG(ERROR) << "Invalid peer architecture (size:" << arch.size() << ")";
        return false;
    }

    peer_arch_ = arch;
    return true;
}

//--------------------------------------------------------------------------------------------------
bool Authenticator::setPeerDisplayName(std::string_view display_name)
{
    if (strLength(display_name) > kMaxDisplayNameLength || !isValidText(display_name, isPrintableChar))
    {
        CLOG(ERROR) << "Invalid peer display name (size:" << display_name.size() << ")";
        return false;
    }

    peer_display_name_ = display_name;
    return true;
}
