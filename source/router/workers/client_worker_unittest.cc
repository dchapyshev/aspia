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

#include "router/workers/client_worker.h"

#include <QDateTime>
#include <QUuid>

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>

#include "base/serialization.h"
#include "base/crypto/totp.h"
#include "proto/router_sync.h"
#include "router/client_admin.h"
#include "router/client_operator.h"
#include "router/loopback_channel.h"
#include "router/router_test_base.h"
#include "router/router_test_worker.h"
#include "router/handlers/two_factor_handler.h"
#include "router/storage/sync_storage.h"

namespace {

// The live sessions of a router: two ordinary ones and the administrator console that sends the
// commands (the last id).
const std::vector<qint64> kSessions = { 1, 2, 7 };
constexpr qint64 kAdminSession = 7;
constexpr qint64 kAllSessions = -1;

} // namespace

//--------------------------------------------------------------------------------------------------
// "Disconnect everybody" must leave the console that asked for it alone: the administrator would
// otherwise drop its own connection and have to pass the two-factor stage again to see the result
// of its own command. Every other command of the admin channel that acts on sessions follows the
// same rule.
TEST(ClientWorkerTest, DisconnectAllSpareTheRequestingSession)
{
    const std::vector<qint64> targets =
        ClientWorker::sessionsToStop(kSessions, kAllSessions, kAdminSession);

    EXPECT_EQ(targets, std::vector<qint64>({ 1, 2 }));
}

//--------------------------------------------------------------------------------------------------
// Nothing else is connected: the command has nothing to do, which is not a failure.
TEST(ClientWorkerTest, DisconnectAllWithNobodyElseSelectsNothing)
{
    const std::vector<qint64> targets =
        ClientWorker::sessionsToStop({ kAdminSession }, kAllSessions, kAdminSession);

    EXPECT_TRUE(targets.empty());
}

//--------------------------------------------------------------------------------------------------
TEST(ClientWorkerTest, DisconnectOneTargetsExactlyThatSession)
{
    const std::vector<qint64> targets = ClientWorker::sessionsToStop(kSessions, 2, kAdminSession);

    EXPECT_EQ(targets, std::vector<qint64>({ 2 }));
}

//--------------------------------------------------------------------------------------------------
// Picking your own session in the list is an explicit decision, so it is carried out.
TEST(ClientWorkerTest, OwnSessionCanBePickedExplicitly)
{
    const std::vector<qint64> targets =
        ClientWorker::sessionsToStop(kSessions, kAdminSession, kAdminSession);

    EXPECT_EQ(targets, std::vector<qint64>({ kAdminSession }));
}

//--------------------------------------------------------------------------------------------------
// The session ended between the list and the command: nothing is selected, and the caller answers
// with an invalid entry id instead of silently reporting success.
TEST(ClientWorkerTest, UnknownSessionSelectsNothing)
{
    EXPECT_TRUE(ClientWorker::sessionsToStop(kSessions, 12345, kAdminSession).empty());
    EXPECT_TRUE(ClientWorker::sessionsToStop({}, 1, kAdminSession).empty());
}

// The list of live sessions, the stop command and the timer are private to the worker; the peer
// reaches them so they can be exercised against real sessions.
class ClientWorkerTestPeer
{
public:
    static std::vector<ClientOperator*>& clients(ClientWorker& worker) { return worker.clients_; }

    static void stopClients(ClientWorker& worker, qint64 user_id, const std::vector<qint64>& token_ids)
    {
        worker.onStopClients(user_id, token_ids);
    }

    static void fireTimer(ClientWorker& worker, TimePoint now) { worker.onTimer(now); }
    static void notifyChanged(ClientWorker& worker, quint32 flags) { worker.onNotifyChanged(flags); }
    static void updateClientsMask(ClientWorker& worker) { worker.updateClientsMask(); }

    // The removal of a session that ended on its own, wired the way onNewConnection does it.
    // The connection is made direct explicitly, because the worker of the stand is never
    // started and sits on its own thread, so an automatic connection would queue forever.
    static void connectFinished(ClientWorker& worker, ClientOperator* client)
    {
        QObject::connect(client, &ClientOperator::sig_finished,
                         &worker, &ClientWorker::onSessionFinished, Qt::DirectConnection);
    }
    static quint32 clientsMask(ClientWorker& worker) { return worker.clients_mask_; }
    static void stop(ClientWorker& worker) { worker.onStop(); }

    static bool isUserLimitReached(ClientWorker& worker, qint64 user_id)
    {
        return worker.isUserLimitReached(user_id);
    }

    static AccessLog& accessLog(ClientWorker& worker) { return worker.access_log_; }

    // The announcement of a change in the synchronized data, wired the way onNewConnection does
    // it. Direct for the same reason as the removal of a session.
    static void connectSyncChanged(ClientWorker& worker, ClientOperator* client)
    {
        QObject::connect(client, &ClientOperator::sig_syncChanged,
                         &worker, &ClientWorker::onSyncChanged, Qt::DirectConnection);
    }

    static void removeUnusedSyncStorages(Database& database)
    {
        ClientWorker::removeUnusedSyncStorages(database);
    }
};

// The stop command against live sessions and which of them the pair (user, token list) takes down.
// The sessions are the real ClientOperator over a real channel on the loopback interface, created
// and stopped in the worker thread the way the router does it. The worker object itself is never
// started, because the command is a plain call and the thread the sessions need is the test
// worker's.
class ClientWorkerStopTest : public RouterTestBase
{
protected:
    void SetUp() override
    {
        RouterTestBase::SetUp();

        secret_ = Totp::generateSecret();
        ASSERT_TRUE(users_.setOtp(admin_.entry_id, secret_, 0));

        std::unique_ptr<RouterTestWorker> worker = std::make_unique<RouterTestWorker>(file_path_);
        worker_ = worker.get();

        workers_.add(std::move(worker));
        workers_.start();
    }

    void TearDown() override
    {
        worker_->invoke([this]() { channels_.clear(); });
    }

    // A session of |user| held by the worker. Of the wiring onNewConnection sets up, the stand
    // reproduces the mask update on passing the stage, the removal on sig_finished and the
    // announcement of a change in the synchronized data. A negative |code_time| leaves the session
    // at the two-factor stage; otherwise the stage is passed with the code of that step (the secret
    // of the built-in administrator). Runs in the worker thread.
    template <typename ClientT = ClientOperator>
    ClientT* addSession(ClientWorker& worker, const RouterUser& user, qint64 code_time,
                        LoopbackChannel** channel_out = nullptr,
                        quint32 session_type = proto::router::SESSION_TYPE_OPERATOR)
    {
        channels_.push_back(std::make_unique<LoopbackChannel>(user, kUserPassword, session_type));
        LoopbackChannel* channel = channels_.back().get();
        EXPECT_NE(channel->routerEnd(), nullptr);
        if (channel_out)
            *channel_out = channel;

        ClientT* client = new ClientT(worker_->database(), worker_->accessLog(), channel->routerEnd(), nullptr);
        ClientWorkerTestPeer::clients(worker).push_back(client);
        QObject::connect(client, &ClientOperator::sig_twoFactorCompleted, client,
                         [&worker]() { ClientWorkerTestPeer::updateClientsMask(worker); });
        ClientWorkerTestPeer::connectFinished(worker, client);
        ClientWorkerTestPeer::connectSyncChanged(worker, client);

        client->start();

        if (code_time >= 0)
        {
            proto::router::ClientToRouter message;
            message.mutable_two_factor_response()->set_totp_code(
                Totp::code(secret_, code_time).toStdString());
            channel->receive(proto::router::CHANNEL_ID_CLIENT, serialize(message));
            EXPECT_TRUE(client->isTwoFactorCompleted());
        }

        return client;
    }

    static QStringList syncUserGuids()
    {
        QStringList user_guids = SyncStorage::userGuids();
        user_guids.sort();
        return user_guids;
    }

    static bool holds(ClientWorker& worker, const ClientOperator* client)
    {
        const std::vector<ClientOperator*>& clients = ClientWorkerTestPeer::clients(worker);
        return std::ranges::find(clients, client) != clients.end();
    }

    // The peers of the sessions. They live in the worker thread and go away there.
    std::vector<std::unique_ptr<LoopbackChannel>> channels_;

    // Destroyed before the database and the temporary directory of the base fixture: the worker
    // thread must be gone before the file it works with.
    WorkerManager workers_;
    RouterTestWorker* worker_ = nullptr;
    QByteArray secret_;
};

//--------------------------------------------------------------------------------------------------
// A revocation of specific tokens stops only the sessions opened with them. The one still at the
// two-factor stage holds no token yet and stays, and so does the session of another token.
TEST_F(ClientWorkerStopTest, TokenRevocationStopsOnlyTheListedSession)
{
    worker_->invoke([&]()
    {
        ClientWorker worker;

        const qint64 now = QDateTime::currentSecsSinceEpoch();
        ClientOperator* revoked = addSession(worker, admin_, now);
        ClientOperator* kept = addSession(worker, admin_, now + Totp::kDefaultStepSec);
        ClientOperator* at_stage = addSession(worker, admin_, -1);

        ASSERT_GT(revoked->tokenId(), 0);
        ASSERT_GT(kept->tokenId(), 0);
        ASSERT_EQ(at_stage->tokenId(), 0);

        ClientWorkerTestPeer::stopClients(worker, admin_.entry_id, { revoked->tokenId() });

        EXPECT_FALSE(holds(worker, revoked));
        EXPECT_TRUE(holds(worker, kept));
        EXPECT_TRUE(holds(worker, at_stage));

        ClientWorkerTestPeer::stop(worker);
    });
}

//--------------------------------------------------------------------------------------------------
// An empty token list means the whole user: every session of theirs goes, the one still at the
// two-factor stage included, and the sessions of other users stay.
TEST_F(ClientWorkerStopTest, FullStopTakesEverySessionOfTheUser)
{
    const RouterUser bob = addUser("bob", proto::router::SESSION_TYPE_OPERATOR);
    ASSERT_GT(bob.entry_id, 0);

    worker_->invoke([&]()
    {
        ClientWorker worker;

        ClientOperator* logged_in = addSession(worker, admin_, QDateTime::currentSecsSinceEpoch());
        ClientOperator* at_stage = addSession(worker, admin_, -1);
        ClientOperator* other_user = addSession(worker, bob, -1);

        ClientWorkerTestPeer::stopClients(worker, admin_.entry_id, {});

        EXPECT_FALSE(holds(worker, logged_in));
        EXPECT_FALSE(holds(worker, at_stage));
        EXPECT_TRUE(holds(worker, other_user));

        ClientWorkerTestPeer::stop(worker);
    });

    // The enrollment the session of bob opened lives in a static map and must not leak into the
    // tests that follow.
    TwoFactorHandler::forgetUser(bob.entry_id);
}

//--------------------------------------------------------------------------------------------------
// An account may not pile up connections without end. The cap is reached by the connections of one
// account only, and the next one is refused instead of costing a live session.
TEST_F(ClientWorkerStopTest, ConnectionsOfOneAccountAreCapped)
{
    const RouterUser bob = addUser("bob", proto::router::SESSION_TYPE_OPERATOR);
    ASSERT_GT(bob.entry_id, 0);

    worker_->invoke([&]()
    {
        ClientWorker worker;

        addSession(worker, bob, -1);

        for (size_t i = 0; i < ClientWorker::kMaxClientsPerUser - 1; ++i)
            addSession(worker, admin_, -1);

        EXPECT_FALSE(ClientWorkerTestPeer::isUserLimitReached(worker, admin_.entry_id));

        addSession(worker, admin_, -1);

        EXPECT_TRUE(ClientWorkerTestPeer::isUserLimitReached(worker, admin_.entry_id));
        EXPECT_FALSE(ClientWorkerTestPeer::isUserLimitReached(worker, bob.entry_id));

        ClientWorkerTestPeer::stop(worker);
    });

    TwoFactorHandler::forgetUser(bob.entry_id);
}

//--------------------------------------------------------------------------------------------------
// The channel error is the only notice the worker gets of a socket that died under a session,
// and it must take exactly that session out of the list.
TEST_F(ClientWorkerStopTest, SocketDeathDropsOnlyTheDeadSession)
{
    worker_->invoke([&]()
    {
        ClientWorker worker;

        const qint64 now = QDateTime::currentSecsSinceEpoch();
        LoopbackChannel* channel = nullptr;
        ClientOperator* dying = addSession(worker, admin_, now, &channel);
        ClientOperator* kept = addSession(worker, admin_, now + Totp::kDefaultStepSec);

        channel->close();

        EXPECT_FALSE(holds(worker, dying));
        EXPECT_TRUE(holds(worker, kept));

        ClientWorkerTestPeer::stop(worker);
    });
}

//--------------------------------------------------------------------------------------------------
// The stage does not wait forever: the timer drops a session that sits at the second factor past
// the timeout and leaves the ones that passed it alone.
TEST_F(ClientWorkerStopTest, StageTimeoutDropsOnlyTheStuckSession)
{
    worker_->invoke([&]()
    {
        ClientWorker worker;

        ClientOperator* ready = addSession(worker, admin_, QDateTime::currentSecsSinceEpoch());
        ClientOperator* stuck = addSession(worker, admin_, -1);

        // Not enough time has passed: both stay.
        ClientWorkerTestPeer::fireTimer(worker, Clock::now());
        EXPECT_TRUE(holds(worker, ready));
        EXPECT_TRUE(holds(worker, stuck));

        // Past the two-minute stage timeout the stuck one goes.
        ClientWorkerTestPeer::fireTimer(worker, Clock::now() + Minutes(3));
        EXPECT_TRUE(holds(worker, ready));
        EXPECT_FALSE(holds(worker, stuck));

        ClientWorkerTestPeer::stop(worker);
    });
}

//--------------------------------------------------------------------------------------------------
// The periodic notifications are data of the session, so they wait for the second factor the same
// way the requests do.
TEST_F(ClientWorkerStopTest, NotificationsWaitForTheSecondFactor)
{
    worker_->invoke([&]()
    {
        ClientWorker worker;

        LoopbackChannel* ready_channel = nullptr;
        LoopbackChannel* stuck_channel = nullptr;
        addSession(worker, admin_, QDateTime::currentSecsSinceEpoch(), &ready_channel);
        addSession(worker, admin_, -1, &stuck_channel);

        ready_channel->clearSent();
        stuck_channel->clearSent();

        ClientWorkerTestPeer::notifyChanged(worker, ClientWorker::NOTIFY_HOSTS);
        ClientWorkerTestPeer::fireTimer(worker, Clock::now());

        ASSERT_EQ(ready_channel->sent().size(), 1);
        proto::router::RouterToClient message;
        ASSERT_TRUE(parse(ready_channel->sent().at(0).buffer, &message));
        ASSERT_TRUE(message.has_notification());
        EXPECT_TRUE(message.notification().hosts_dirty());

        EXPECT_TRUE(stuck_channel->nothingSent());

        ClientWorkerTestPeer::stop(worker);
    });
}

//--------------------------------------------------------------------------------------------------
// The user lists only the administrators watch ride the admin flush. The notification of an
// administrator carries the bit, and an operator hears nothing of it at all.
TEST_F(ClientWorkerStopTest, UsersDirtyReachesTheAdminSessions)
{
    worker_->invoke([&]()
    {
        ClientWorker worker;

        const qint64 now = QDateTime::currentSecsSinceEpoch();
        LoopbackChannel* admin_channel = nullptr;
        LoopbackChannel* operator_channel = nullptr;
        addSession<ClientAdmin>(worker, admin_, now, &admin_channel,
                                proto::router::SESSION_TYPE_ADMIN);
        addSession(worker, admin_, now + Totp::kDefaultStepSec, &operator_channel);

        admin_channel->clearSent();
        operator_channel->clearSent();

        ClientWorkerTestPeer::notifyChanged(worker, ClientWorker::NOTIFY_USERS);
        ClientWorkerTestPeer::fireTimer(worker, Clock::now());

        ASSERT_EQ(admin_channel->sent().size(), 1);
        proto::router::RouterToClient message;
        ASSERT_TRUE(parse(admin_channel->sent().at(0).buffer, &message));
        ASSERT_TRUE(message.has_notification());
        EXPECT_TRUE(message.notification().users_dirty());

        EXPECT_TRUE(operator_channel->nothingSent());

        ClientWorkerTestPeer::stop(worker);
    });
}

//--------------------------------------------------------------------------------------------------
// The kinds mask feeds the relay statistics polling, so it counts only the sessions that passed
// the second factor. A peer that holds the password alone must not switch that work on, and the
// mask catches up once the stage is passed.
TEST_F(ClientWorkerStopTest, ClientsMaskWaitsForTheSecondFactor)
{
    worker_->invoke([&]()
    {
        ClientWorker worker;

        LoopbackChannel* channel = nullptr;
        ClientOperator* client = addSession(worker, admin_, -1, &channel);
        ClientWorkerTestPeer::updateClientsMask(worker);
        EXPECT_EQ(ClientWorkerTestPeer::clientsMask(worker), 0u);

        proto::router::ClientToRouter message;
        message.mutable_two_factor_response()->set_totp_code(
            Totp::code(secret_, QDateTime::currentSecsSinceEpoch()).toStdString());
        channel->receive(proto::router::CHANNEL_ID_CLIENT, serialize(message));

        ASSERT_TRUE(client->isTwoFactorCompleted());
        EXPECT_EQ(ClientWorkerTestPeer::clientsMask(worker),
                  quint32(ClientWorker::CLIENT_OPERATORS));

        ClientWorkerTestPeer::stop(worker);
    });
}

class ClientWorkerPruneTest : public RouterTestBase
{
protected:
    void SetUp() override
    {
        RouterTestBase::SetUp();

        std::unique_ptr<RouterTestWorker> worker = std::make_unique<RouterTestWorker>(file_path_);
        worker_ = worker.get();

        workers_.add(std::move(worker));
        workers_.start();
    }

    void addEntry(qint64 age_days)
    {
        AccessLog::Record record;
        record.user_id = admin_.entry_id;
        record.user_name = "admin";
        record.host_id = HostId(1);
        ASSERT_TRUE(access_log_.addEntry(record));

        const qint64 time = QDateTime::currentSecsSinceEpoch() - age_days * 24 * 3600;
        ASSERT_TRUE(execRaw(access_log_file_path_,
            QString("UPDATE access_log SET time=%1 WHERE id=(SELECT MAX(id) FROM access_log)").arg(time)));
    }

    qint64 entryCount() { return countRaw(access_log_file_path_, "SELECT COUNT(*) FROM access_log"); }

    // Destroyed before the database and the temporary directory of the base fixture, because the
    // worker thread must be gone before the file it works with.
    WorkerManager workers_;
    RouterTestWorker* worker_ = nullptr;
};

//--------------------------------------------------------------------------------------------------
// The first tick prunes the log right after the start, and the next prune waits an hour.
TEST_F(ClientWorkerPruneTest, LogIsPrunedOnStartAndThenHourly)
{
    addEntry(31);
    addEntry(29);

    {
        Settings settings;
        settings.setAccessLogDays(30);
        ASSERT_TRUE(settings.sync());
    }
    Settings::load();

    std::unique_ptr<ClientWorker> worker;
    const TimePoint start = Clock::now();

    worker_->invoke([&]()
    {
        worker = std::make_unique<ClientWorker>();
        ASSERT_TRUE(ClientWorkerTestPeer::accessLog(*worker).open(access_log_file_path_));
        ClientWorkerTestPeer::fireTimer(*worker, start);
    });
    EXPECT_EQ(entryCount(), 1);

    addEntry(31);

    worker_->invoke([&]() { ClientWorkerTestPeer::fireTimer(*worker, start + Minutes(59)); });
    EXPECT_EQ(entryCount(), 2);

    worker_->invoke([&]() { ClientWorkerTestPeer::fireTimer(*worker, start + Hours(1)); });
    EXPECT_EQ(entryCount(), 1);

    worker_->invoke([&]()
    {
        ClientWorkerTestPeer::stop(*worker);
        EXPECT_FALSE(ClientWorkerTestPeer::accessLog(*worker).isValid());
        worker.reset();
    });
}

//--------------------------------------------------------------------------------------------------
TEST_F(ClientWorkerPruneTest, ExpiredDeviceTokensArePrunedOnTheTick)
{
    std::string dead_token;
    qint64 dead_token_id = 0;
    ASSERT_TRUE(device_tokens_.issue(admin_.entry_id, "127.0.0.1", &dead_token, &dead_token_id));
    ASSERT_TRUE(execRaw(QString("UPDATE client_device_tokens SET last_used_at=last_used_at-%1 "
                                "WHERE token_id=%2").arg(15 * 86400).arg(dead_token_id)));

    std::string live_token;
    ASSERT_TRUE(device_tokens_.issue(admin_.entry_id, "127.0.0.2", &live_token));

    worker_->invoke([&]()
    {
        ClientWorker worker;
        ClientWorkerTestPeer::fireTimer(worker, Clock::now());
        ClientWorkerTestPeer::stop(worker);
    });

    qint64 user_id = 0;
    EXPECT_EQ(device_tokens_.find(dead_token, &user_id), proto::router::kErrorNotFound);
    EXPECT_EQ(device_tokens_.find(live_token, &user_id), proto::router::kErrorOk);
}

//--------------------------------------------------------------------------------------------------
// A stored record is announced to the sessions of the same user that asked about the
// synchronization, and not to the one that stored it. The announced session reads the record
// from its own connection to the storage of the user.
TEST_F(ClientWorkerStopTest, SyncChangeIsToldToTheOtherSessionsOfTheUser)
{
    const RouterUser bob = addUser("bob", proto::router::SESSION_TYPE_OPERATOR);
    ASSERT_GT(bob.entry_id, 0);
    ASSERT_TRUE(users_.setOtp(bob.entry_id, secret_, 0));

    worker_->invoke([&]()
    {
        ClientWorker worker;

        const qint64 now = QDateTime::currentSecsSinceEpoch();
        LoopbackChannel* idle_channel = nullptr;
        LoopbackChannel* sender_channel = nullptr;
        LoopbackChannel* listener_channel = nullptr;
        LoopbackChannel* at_stage_channel = nullptr;
        LoopbackChannel* other_user_channel = nullptr;

        addSession(worker, admin_, now, &idle_channel);
        ASSERT_TRUE(execRaw("UPDATE users SET otp_counter=0"));
        addSession(worker, admin_, now, &sender_channel);
        addSession(worker, admin_, now + Totp::kDefaultStepSec, &listener_channel);
        addSession(worker, admin_, -1, &at_stage_channel);
        addSession(worker, bob, now, &other_user_channel);

        proto::router::SyncToRouter storage_info_request;
        storage_info_request.mutable_storage_info_request()->set_request_id(1);

        for (LoopbackChannel* channel : { listener_channel, at_stage_channel, other_user_channel })
            channel->receive(proto::router::CHANNEL_ID_SYNC, serialize(storage_info_request));

        proto::router::SyncToRouter storage_key_request;
        storage_key_request.mutable_storage_key_request()->set_request_id(2);
        storage_key_request.mutable_storage_key_request()->set_mode(proto::router::SyncStorageKeyRequest::MODE_CREATE);

        proto::router::SyncStorageKey* key = storage_key_request.mutable_storage_key_request()->mutable_key();
        key->set_salt("salt");
        key->set_verifier("verifier");
        key->set_data("data");

        sender_channel->receive(proto::router::CHANNEL_ID_SYNC, serialize(storage_key_request));

        proto::router::RouterToSync created;
        ASSERT_FALSE(sender_channel->sent().empty());
        ASSERT_TRUE(parse(sender_channel->sent().back().buffer, &created));
        ASSERT_EQ(created.storage_info().error_code(), proto::router::kErrorOk);

        const std::string storage_id = created.storage_info().storage_id();

        const std::vector<LoopbackChannel*> channels =
            { idle_channel, sender_channel, listener_channel, at_stage_channel, other_user_channel };

        for (LoopbackChannel* channel : channels)
            channel->clearSent();

        proto::router::SyncToRouter record_request;
        record_request.mutable_record_request()->set_request_id(3);
        record_request.mutable_record_request()->set_storage_id(storage_id);

        proto::router::SyncRecord* record = record_request.mutable_record_request()->add_record();
        record->set_type(proto::router::SYNC_DATA_TYPE_CREDENTIALS);
        record->set_id("a");
        record->set_data("data");

        sender_channel->receive(proto::router::CHANNEL_ID_SYNC, serialize(record_request));

        for (LoopbackChannel* channel : { idle_channel, at_stage_channel, other_user_channel })
            EXPECT_TRUE(channel->nothingSent());

        proto::router::RouterToSync stored;
        ASSERT_EQ(sender_channel->sent().size(), 1);
        ASSERT_TRUE(parse(sender_channel->sent().at(0).buffer, &stored));
        ASSERT_TRUE(stored.has_record_result());
        EXPECT_EQ(stored.record_result().error_code(), proto::router::kErrorOk);

        ASSERT_EQ(listener_channel->sent().size(), 1);
        EXPECT_EQ(listener_channel->sent().at(0).channel_id, proto::router::CHANNEL_ID_SYNC);

        proto::router::RouterToSync announced;
        ASSERT_TRUE(parse(listener_channel->sent().at(0).buffer, &announced));
        ASSERT_TRUE(announced.has_storage_notification());
        EXPECT_EQ(announced.storage_notification().revision(), 1);

        proto::router::SyncToRouter list_request;
        list_request.mutable_record_list_request()->set_request_id(4);
        list_request.mutable_record_list_request()->set_storage_id(storage_id);
        list_request.mutable_record_list_request()->set_type(proto::router::SYNC_DATA_TYPE_CREDENTIALS);
        list_request.mutable_record_list_request()->set_count(proto::router::kMaxSyncPageSize);

        listener_channel->receive(proto::router::CHANNEL_ID_SYNC, serialize(list_request));

        proto::router::RouterToSync list;
        ASSERT_TRUE(parse(listener_channel->sent().back().buffer, &list));
        ASSERT_EQ(list.record_list().error_code(), proto::router::kErrorOk);
        ASSERT_EQ(list.record_list().record_size(), 1);
        EXPECT_EQ(list.record_list().record(0).id(), "a");

        ClientWorkerTestPeer::stop(worker);
    });

    TwoFactorHandler::forgetUser(bob.entry_id);
}

//--------------------------------------------------------------------------------------------------
TEST_F(ClientWorkerStopTest, SyncStoragesOfMissingUsersAreRemoved)
{
    const RouterUser bob = addUser("bob", proto::router::SESSION_TYPE_OPERATOR);
    ASSERT_GT(bob.entry_id, 0);

    const QString missing_user_guid = QUuid::createUuid().toString(QUuid::WithoutBraces);

    for (const QString& user_guid : { admin_.guid, bob.guid, missing_user_guid })
    {
        SyncStorage storage;
        ASSERT_TRUE(storage.open(user_guid));
    }

    QStringList kept = { admin_.guid, bob.guid };
    kept.sort();

    ClientWorkerTestPeer::removeUnusedSyncStorages(db_);
    EXPECT_EQ(syncUserGuids(), kept);

    ASSERT_EQ(users_.remove(bob.entry_id), proto::router::kErrorOk);

    ClientWorkerTestPeer::removeUnusedSyncStorages(db_);
    EXPECT_EQ(syncUserGuids(), QStringList({ admin_.guid }));
}
