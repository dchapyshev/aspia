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

#include "router/handlers/host_request_handler.h"

#include "base/serialization.h"
#include "base/net/tcp_channel.h"
#include "proto/router_client.h"
#include "proto/router_manager.h"
#include "router/router_test_base.h"
#include "router/workers/client_worker.h"

// The host edit of the manager channel against a real database.
class HostRequestHandlerTest : public RouterTestBase
{
protected:
    void SetUp() override
    {
        RouterTestBase::SetUp();

        host_id_ = addHost("hash-1");
        ASSERT_NE(host_id_, kInvalidHostId);

        workspace_id_ = addWorkspace("alpha");
        ASSERT_GT(workspace_id_, 0);
        ASSERT_EQ(moveHost(host_id_, workspace_id_), proto::router::kErrorOk);
    }

    RequestResult handle(const proto::router::HostRequest& request)
    {
        return handleHostRequest(db_, caller_, request);
    }

    // An edit that keeps the host where it is. The workspace of the request is the workspace the
    // host ends up in, so a request that names none would release it.
    proto::router::HostRequest makeRequest(HostId host_id, qint64 group_id,
                                           std::string_view display_name)
    {
        proto::router::HostRequest request = makeMoveRequest(host_id, 0, group_id, display_name);
        request.mutable_host()->set_workspace_id(findHost(host_id).workspace_id());
        return request;
    }

    proto::router::HostRequest makeMoveRequest(HostId host_id, qint64 workspace_id,
                                               qint64 group_id, std::string_view display_name)
    {
        proto::router::HostRequest request;
        request.set_command_name(proto::router::kCommandHostModify);

        // An edit carries the whole editable state of the host as the client saw it: the
        // revision and the note come from the stored record, the way the dialogs send them.
        const proto::router::Host stored = findHost(host_id);

        proto::router::Host* host = request.mutable_host();
        host->set_host_id(host_id);
        host->set_workspace_id(workspace_id);
        host->set_group_id(group_id);
        host->set_display_name(std::string(display_name));
        host->set_comment(stored.comment());
        host->set_revision(stored.revision());
        return request;
    }

    proto::router::HostRequest makeChannelRequest(HostId host_id, std::string_view update_channel)
    {
        proto::router::HostRequest request;
        request.set_command_name(proto::router::kCommandHostChannel);
        request.mutable_host()->set_host_id(host_id);
        request.mutable_host()->set_update_channel(std::string(update_channel));
        return request;
    }

    qint64 addGroup(qint64 workspace_id, const QString& name)
    {
        qint64 entry_id = -1;
        if (groups_.add(workspace_id, 0, name.toStdString(), std::string_view(), &entry_id) !=
            proto::router::kErrorOk)
        {
            return -1;
        }
        return entry_id;
    }

    HostId host_id_ = kInvalidHostId;
    qint64 workspace_id_ = 0;
};

//--------------------------------------------------------------------------------------------------
TEST_F(HostRequestHandlerTest, MemberEditsHostAndNotifies)
{
    proto::router::HostRequest request = makeRequest(host_id_, 0, "display");
    request.mutable_host()->set_comment("encrypted-comment");

    const RequestResult result = handle(request);

    EXPECT_EQ(result.error_code, proto::router::kErrorOk);
    EXPECT_EQ(result.notify_flags, quint32(ClientWorker::NOTIFY_HOSTS));

    const proto::router::Host stored = findHost(host_id_);
    EXPECT_EQ(stored.display_name(), "display");
    EXPECT_EQ(stored.comment(), "encrypted-comment");
    EXPECT_GT(stored.last_modify(), 0);
}

//--------------------------------------------------------------------------------------------------
// Every stored field comes back in the host list, and a reply larger than the message limit of the
// channel is not sent but ends the session instead. Two hosts carrying a three-megabyte comment
// were enough to push the list of one group past that limit, and since the records stay in the
// database the session was torn down again after every reconnect. So the fields are bounded here.
TEST_F(HostRequestHandlerTest, OversizedFieldsAreRejected)
{
    const struct { const char* what; size_t size; } kCases[] = {
        { "display_name", proto::router::kMaxEntryNameLength + 1 },
        { "comment",      proto::router::kMaxCommentLength + 1 }
    };

    for (const auto& test_case : kCases)
    {
        proto::router::HostRequest request = makeRequest(host_id_, 0, "display");
        proto::router::Host* host = request.mutable_host();
        const std::string oversized(test_case.size, 'x');

        if (test_case.what == std::string_view("display_name"))
            host->set_display_name(oversized);
        else
            host->set_comment(oversized);

        EXPECT_EQ(handle(request).error_code, proto::router::kErrorInvalidData) << test_case.what;
    }

    // Nothing of any of those requests reached the record.
    const proto::router::Host stored = findHost(host_id_);
    EXPECT_TRUE(stored.display_name().empty());
    EXPECT_TRUE(stored.comment().empty());
}

//--------------------------------------------------------------------------------------------------
// Only an administrator chooses the update channel, and that is a command of its own. The edit
// of the manager channel ignores a channel it carries.
TEST_F(HostRequestHandlerTest, MemberEditDoesNotChangeUpdateChannel)
{
    proto::router::HostRequest request = makeRequest(host_id_, 0, "display");
    request.mutable_host()->set_update_channel("beta");

    EXPECT_EQ(handle(request).error_code, proto::router::kErrorOk);

    const proto::router::Host stored = findHost(host_id_);
    EXPECT_EQ(stored.display_name(), "display");
    EXPECT_EQ(stored.update_channel(), "stable");
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostRequestHandlerTest, ChannelCommandSetsUpdateChannelAndNotifies)
{
    const qint64 revision = findHost(host_id_).revision();

    const RequestResult result = handleHostChannelRequest(db_, makeChannelRequest(host_id_, "beta"));

    EXPECT_EQ(result.error_code, proto::router::kErrorOk);
    EXPECT_EQ(result.notify_flags, quint32(ClientWorker::NOTIFY_HOSTS));

    const proto::router::Host stored = findHost(host_id_);
    EXPECT_EQ(stored.update_channel(), "beta");
    EXPECT_EQ(stored.revision(), revision);
}

//--------------------------------------------------------------------------------------------------
// A channel the router does not mirror would silently leave the host without updates, so it is refused.
TEST_F(HostRequestHandlerTest, UnknownUpdateChannelIsRejected)
{
    for (const char* channel : { "nightly", "Stable", " " })
    {
        const RequestResult result = handleHostChannelRequest(db_, makeChannelRequest(host_id_, channel));
        EXPECT_EQ(result.error_code, proto::router::kErrorInvalidData) << channel;
        EXPECT_EQ(result.notify_flags, 0u) << channel;
    }

    EXPECT_EQ(findHost(host_id_).update_channel(), "stable");
}

//--------------------------------------------------------------------------------------------------
// An empty channel is how a host is taken out of the automatic updates.
TEST_F(HostRequestHandlerTest, EmptyUpdateChannelIsAccepted)
{
    EXPECT_EQ(handleHostChannelRequest(db_, makeChannelRequest(host_id_, std::string_view())).error_code,
              proto::router::kErrorOk);
    EXPECT_TRUE(findHost(host_id_).update_channel().empty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostRequestHandlerTest, UpdateChannelOfUnknownHostIsNotFound)
{
    const RequestResult result = handleHostChannelRequest(db_, makeChannelRequest(HostId(54321), "beta"));
    EXPECT_EQ(result.error_code, proto::router::kErrorNotFound);
    EXPECT_EQ(result.notify_flags, 0u);
}

//--------------------------------------------------------------------------------------------------
// The bounds are maximums and not a step below one, so a request that sits exactly on them is
// stored. The name is counted in characters, so a cyrillic one fits although its bytes do not.
TEST_F(HostRequestHandlerTest, FieldsAtTheLimitAreAccepted)
{
    const std::string display_name = QString(proto::router::kMaxEntryNameLength, QChar(0x0410)).toStdString();

    proto::router::HostRequest request = makeRequest(host_id_, 0, "display");
    proto::router::Host* host = request.mutable_host();
    host->set_display_name(display_name);
    host->set_comment(std::string(proto::router::kMaxCommentLength, 'c'));

    EXPECT_EQ(handle(request).error_code, proto::router::kErrorOk);

    const proto::router::Host stored = findHost(host_id_);
    EXPECT_EQ(stored.display_name(), display_name);
    EXPECT_EQ(stored.comment().size(), proto::router::kMaxCommentLength);
}

//--------------------------------------------------------------------------------------------------
// The scenario the bounds exist for, end to end. Two hosts of one workspace are fed a comment of
// three megabytes each. With both edits refused the group listing serializes to something the
// channel can carry, where before it came to 6291527 bytes against a limit of 5242880.
TEST_F(HostRequestHandlerTest, HostListStaysSendableAfterOversizedEdits)
{
    const HostId second_id = addHost("hash-2");
    ASSERT_NE(second_id, kInvalidHostId);
    ASSERT_TRUE(execRaw(QString("UPDATE hosts SET workspace_id=%1 WHERE id=%2")
                        .arg(workspace_id_).arg(second_id)));

    for (HostId id : { host_id_, second_id })
    {
        proto::router::HostRequest request = makeRequest(id, 0, "display");
        request.mutable_host()->set_comment(std::string(3 * 1024 * 1024, 'x'));
        EXPECT_EQ(handle(request).error_code, proto::router::kErrorInvalidData);
    }

    proto::router::HostListRequest list_request;
    list_request.set_mode(proto::router::HostListRequest::MODE_FILTERED);
    list_request.set_workspace_id(workspace_id_);
    list_request.set_group_id(0);
    list_request.set_offset(0);
    list_request.set_count(proto::router::kMaxHostPageSize);

    caller_.session_type = proto::router::SESSION_TYPE_MANAGER;

    proto::router::RouterToClient message;
    proto::router::HostList* list = message.mutable_host_list();
    handleHostList(db_, caller_, list_request, list);

    ASSERT_EQ(list->error_code(), proto::router::kErrorOk);
    ASSERT_EQ(list->host_size(), 2);
    EXPECT_LE(serialize(message).size(), qsizetype(TcpChannel::kMaxMessageSize));
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostRequestHandlerTest, UnknownCommandIsInvalidRequest)
{
    proto::router::HostRequest request = makeRequest(host_id_, 0, "display");
    request.set_command_name(proto::router::kCommandHostDisconnect);

    const RequestResult result = handle(request);

    EXPECT_EQ(result.error_code, proto::router::kErrorInvalidRequest);
    EXPECT_EQ(result.notify_flags, 0u);
    EXPECT_TRUE(findHost(host_id_).display_name().empty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostRequestHandlerTest, UnknownHostIsNotFound)
{
    const RequestResult result = handle(makeRequest(HostId(12345), 0, "display"));

    EXPECT_EQ(result.error_code, proto::router::kErrorNotFound);
    EXPECT_EQ(result.notify_flags, 0u);
}

//--------------------------------------------------------------------------------------------------
// A host outside any workspace has no group key, so its encrypted fields cannot be produced by
// anyone - editing it is refused until it is assigned to a workspace.
TEST_F(HostRequestHandlerTest, UnassignedHostCannotBeEdited)
{
    const HostId free_host = addHost("hash-2");
    ASSERT_NE(free_host, kInvalidHostId);

    const RequestResult result = handle(makeRequest(free_host, 0, "display"));

    EXPECT_EQ(result.error_code, proto::router::kErrorAccessDenied);
    EXPECT_TRUE(findHost(free_host).display_name().empty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostRequestHandlerTest, NonMemberCannotEditHost)
{
    const RouterUser client = addUser("client",
                                      proto::router::SESSION_TYPE_OPERATOR);
    ASSERT_TRUE(client.isValid());

    caller_.user_id = client.entry_id;
    caller_.name = client.name.toStdString();

    const RequestResult result = handle(makeRequest(host_id_, 0, "display"));

    EXPECT_EQ(result.error_code, proto::router::kErrorAccessDenied);
    EXPECT_EQ(result.notify_flags, 0u);
    EXPECT_TRUE(findHost(host_id_).display_name().empty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostRequestHandlerTest, HostIsMovedIntoGroupOfItsWorkspace)
{
    const qint64 group_id = addGroup(workspace_id_, "servers");
    ASSERT_GT(group_id, 0);

    const RequestResult result = handle(makeRequest(host_id_, group_id, "display"));

    EXPECT_EQ(result.error_code, proto::router::kErrorOk);
    EXPECT_EQ(findHost(host_id_).group_id(), group_id);
}

//--------------------------------------------------------------------------------------------------
// The hosts table has no foreign key on group_id, so a group of another workspace would orphan the
// host in a tree it does not belong to.
TEST_F(HostRequestHandlerTest, GroupOfAnotherWorkspaceIsRejected)
{
    const qint64 other_id = addWorkspace("beta");
    ASSERT_GT(other_id, 0);

    const qint64 foreign_group = addGroup(other_id, "foreign");
    ASSERT_GT(foreign_group, 0);

    const RequestResult result =
        handle(makeRequest(host_id_, foreign_group, "display"));

    EXPECT_EQ(result.error_code, proto::router::kErrorInvalidData);
    EXPECT_EQ(result.notify_flags, 0u);
    EXPECT_EQ(findHost(host_id_).group_id(), 0);
    EXPECT_TRUE(findHost(host_id_).display_name().empty());
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostRequestHandlerTest, UnknownGroupIsRejected)
{
    const RequestResult result = handle(makeRequest(host_id_, 12345, "display"));

    EXPECT_EQ(result.error_code, proto::router::kErrorInvalidData);
    EXPECT_EQ(findHost(host_id_).group_id(), 0);
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostRequestHandlerTest, NegativeGroupIsRejected)
{
    const RequestResult result = handle(makeRequest(host_id_, -1, "display"));

    EXPECT_EQ(result.error_code, proto::router::kErrorInvalidData);
    EXPECT_EQ(findHost(host_id_).group_id(), 0);
}

//--------------------------------------------------------------------------------------------------
// An administrator claims a free host for a workspace and releases it back.
TEST_F(HostRequestHandlerTest, AdminMovesHostBetweenWorkspaces)
{
    caller_.session_type = proto::router::SESSION_TYPE_ADMIN;

    const HostId free_host = addHost("hash-2");
    ASSERT_NE(free_host, kInvalidHostId);

    const RequestResult claimed =
        handle(makeMoveRequest(free_host, workspace_id_, 0, "display"));
    EXPECT_EQ(claimed.error_code, proto::router::kErrorOk);
    EXPECT_EQ(claimed.notify_flags, quint32(ClientWorker::NOTIFY_HOSTS));
    EXPECT_EQ(findHost(free_host).workspace_id(), workspace_id_);

    const RequestResult released = handle(makeMoveRequest(free_host, 0, 0, "display"));
    EXPECT_EQ(released.error_code, proto::router::kErrorOk);
    EXPECT_EQ(findHost(free_host).workspace_id(), 0);
}

//--------------------------------------------------------------------------------------------------
// An administrator that acts on the current state of the host moves it between workspaces
// directly.
TEST_F(HostRequestHandlerTest, AdminMovesHostDirectlyToAnotherWorkspace)
{
    caller_.session_type = proto::router::SESSION_TYPE_ADMIN;

    const qint64 other_id = addWorkspace("beta");
    ASSERT_GT(other_id, 0);

    const RequestResult result = handle(makeMoveRequest(host_id_, other_id, 0, "display"));

    EXPECT_EQ(result.error_code, proto::router::kErrorOk);
    EXPECT_EQ(findHost(host_id_).workspace_id(), other_id);
}

//--------------------------------------------------------------------------------------------------
// An edit built on a stale revision is refused, and the sender is told to refetch. The revision
// of the request is what carries the base state to the check.
TEST_F(HostRequestHandlerTest, StaleHostEditIsConflict)
{
    caller_.session_type = proto::router::SESSION_TYPE_ADMIN;

    proto::router::HostRequest stale = makeRequest(host_id_, 0, "loser");

    // A concurrent edit moves the revision after the snapshot of |stale| was taken.
    ASSERT_EQ(handle(makeRequest(host_id_, 0, "winner")).error_code, proto::router::kErrorOk);

    const RequestResult result = handle(stale);

    EXPECT_EQ(result.error_code, proto::router::kErrorConflict);
    EXPECT_EQ(result.notify_flags, 0u);
    EXPECT_EQ(findHost(host_id_).display_name(), "winner");
}

//--------------------------------------------------------------------------------------------------
// Which workspace holds a host is an administrator's call. A member of the workspace edits the
// host but cannot take it out.
TEST_F(HostRequestHandlerTest, MemberCannotMoveHostBetweenWorkspaces)
{
    const RequestResult released = handle(makeMoveRequest(host_id_, 0, 0, "display"));

    EXPECT_EQ(released.error_code, proto::router::kErrorAccessDenied);
    EXPECT_EQ(findHost(host_id_).workspace_id(), workspace_id_);

    const HostId free_host = addHost("hash-2");
    ASSERT_NE(free_host, kInvalidHostId);

    const RequestResult claimed =
        handle(makeMoveRequest(free_host, workspace_id_, 0, "display"));

    EXPECT_EQ(claimed.error_code, proto::router::kErrorAccessDenied);
    EXPECT_EQ(findHost(free_host).workspace_id(), 0);
}

//--------------------------------------------------------------------------------------------------
// The group of the request belongs to the workspace the host ends up in, not to the one it is
// leaving.
TEST_F(HostRequestHandlerTest, GroupIsCheckedAgainstTheTargetWorkspace)
{
    caller_.session_type = proto::router::SESSION_TYPE_ADMIN;

    const qint64 other_id = addWorkspace("beta");
    ASSERT_GT(other_id, 0);
    const qint64 other_group = addGroup(other_id, "servers");
    ASSERT_GT(other_group, 0);

    const HostId free_host = addHost("hash-2");
    ASSERT_NE(free_host, kInvalidHostId);

    EXPECT_EQ(handle(makeMoveRequest(free_host, other_id, other_group, "display")).error_code,
              proto::router::kErrorOk);
    EXPECT_EQ(findHost(free_host).group_id(), other_group);

    EXPECT_EQ(handle(makeMoveRequest(host_id_, workspace_id_, other_group, "display")).error_code,
              proto::router::kErrorInvalidData);
}

//--------------------------------------------------------------------------------------------------
// A released host keeps nothing of the workspace it left. The note is the host's own and stays.
TEST_F(HostRequestHandlerTest, ReleasedHostLosesGroupAndKeepsComment)
{
    caller_.session_type = proto::router::SESSION_TYPE_ADMIN;

    const qint64 group_id = addGroup(workspace_id_, "servers");
    ASSERT_GT(group_id, 0);

    proto::router::HostRequest request = makeRequest(host_id_, group_id, "display");
    request.mutable_host()->set_comment("note");
    ASSERT_EQ(handle(request).error_code, proto::router::kErrorOk);

    ASSERT_EQ(handle(makeMoveRequest(host_id_, 0, group_id, "display")).error_code,
              proto::router::kErrorOk);

    const proto::router::Host stored = findHost(host_id_);
    EXPECT_EQ(stored.workspace_id(), 0);
    EXPECT_EQ(stored.group_id(), 0);
    EXPECT_EQ(stored.comment(), "note");
}

// The host lists and the search of the client channel: what every session type is allowed to see.
class HostListTest : public RouterTestBase
{
protected:
    void SetUp() override
    {
        RouterTestBase::SetUp();

        caller_.session_type = proto::router::SESSION_TYPE_ADMIN;

        workspace_id_ = addWorkspace("alpha");
        ASSERT_GT(workspace_id_, 0);
    }

    // A host assigned to the given workspace and group.
    HostId addHostTo(std::string_view key_hash, qint64 workspace_id, qint64 group_id,
                     std::string_view display_name)
    {
        const HostId host_id = addHost(key_hash);
        if (host_id == kInvalidHostId)
            return kInvalidHostId;

        if (hosts_.modify(host_id, findHost(host_id).revision(), workspace_id, group_id,
                          display_name, std::string_view()) != proto::router::kErrorOk)
        {
            return kInvalidHostId;
        }

        return host_id;
    }

    proto::router::HostListRequest hostListRequest(proto::router::HostListRequest::Mode mode,
                                                   qint64 workspace_id, qint64 group_id)
    {
        proto::router::HostListRequest request;
        request.set_mode(mode);
        request.set_workspace_id(workspace_id);
        request.set_group_id(group_id);
        // The page is mandatory; a test that is not about paging asks for the largest one.
        request.set_offset(0);
        request.set_count(proto::router::kMaxHostPageSize);
        return request;
    }

    proto::router::HostList hostList(const proto::router::HostListRequest& request)
    {
        proto::router::HostList out;
        handleHostList(db_, caller_, request, &out);
        return out;
    }

    // The fields a host reports about itself when it connects.
    bool setHostInfo(HostId host_id, std::string_view cpu_arch, std::string_view version,
                     std::string_view os_name, std::string_view address)
    {
        return hosts_.updateInfo(host_id, "hwid", "computer", cpu_arch, version, os_name, address);
    }

    proto::router::HostList filteredHostList(const proto::router::HostFilter& filter)
    {
        proto::router::HostListRequest request =
            hostListRequest(proto::router::HostListRequest::MODE_ALL, 0, 0);
        *request.mutable_filter() = filter;
        return hostList(request);
    }

    static std::set<quint64> hostIds(const proto::router::HostList& list)
    {
        std::set<quint64> host_ids;
        for (const proto::router::Host& host : list.host())
            host_ids.insert(host.host_id());
        return host_ids;
    }

    proto::router::HostSearchResult searchHosts(const QString& query)
    {
        proto::router::HostSearchRequest request;
        request.set_query(query.toStdString());
        // The page is mandatory; a test that is not about paging asks for the largest one.
        request.set_offset(0);
        request.set_count(proto::router::kMaxHostPageSize);

        proto::router::HostSearchResult out;
        handleHostSearch(db_, caller_, request, &out);
        return out;
    }

    qint64 workspace_id_ = 0;
};

//--------------------------------------------------------------------------------------------------
// The unfiltered list is the admin view of the whole installation: every host, assigned or not.
TEST_F(HostListTest, AdminSeesEveryHostInModeAll)
{
    ASSERT_NE(addHostTo("hash-1", workspace_id_, 0, "first"), kInvalidHostId);
    ASSERT_NE(addHost("hash-2"), kInvalidHostId);

    const proto::router::HostList list =
        hostList(hostListRequest(proto::router::HostListRequest::MODE_ALL, 0, 0));

    EXPECT_EQ(list.error_code(), proto::router::kErrorOk);
    EXPECT_EQ(list.host_size(), 2);
    EXPECT_EQ(list.total_count(), 2);
}

//--------------------------------------------------------------------------------------------------
// The unfiltered list ignores workspace membership, so only an administrator may ask for it.
TEST_F(HostListTest, NonAdminCannotUseModeAll)
{
    const RouterUser client = addUser("client",
                                      proto::router::SESSION_TYPE_OPERATOR);
    ASSERT_TRUE(client.isValid());
    setCaller(client, proto::router::SESSION_TYPE_OPERATOR);

    const proto::router::HostList list =
        hostList(hostListRequest(proto::router::HostListRequest::MODE_ALL, 0, 0));

    EXPECT_EQ(list.error_code(), proto::router::kErrorAccessDenied);
    EXPECT_EQ(list.host_size(), 0);
    EXPECT_EQ(list.total_count(), 0);
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostListTest, FilteredListRequiresWorkspaceAccess)
{
    const RouterUser client = addUser("client",
                                      proto::router::SESSION_TYPE_OPERATOR);
    ASSERT_TRUE(client.isValid());
    ASSERT_NE(addHostTo("hash-1", workspace_id_, 0, "first"), kInvalidHostId);

    setCaller(client, proto::router::SESSION_TYPE_OPERATOR);

    const proto::router::HostList list = hostList(
        hostListRequest(proto::router::HostListRequest::MODE_FILTERED, workspace_id_, 0));

    EXPECT_EQ(list.error_code(), proto::router::kErrorAccessDenied);
    EXPECT_EQ(list.host_size(), 0);

    // The reply still echoes the selection so the client can route it.
    EXPECT_EQ(list.workspace_id(), workspace_id_);
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostListTest, FilteredListIsScopedToWorkspaceAndGroup)
{
    qint64 group_id = -1;
    ASSERT_EQ(groups_.add(workspace_id_, 0, "servers", std::string_view(), &group_id), proto::router::kErrorOk);

    ASSERT_NE(addHostTo("hash-1", workspace_id_, group_id, "in-group"), kInvalidHostId);
    ASSERT_NE(addHostTo("hash-2", workspace_id_, 0, "at-root"), kInvalidHostId);
    ASSERT_NE(addHost("hash-3"), kInvalidHostId); // Unassigned.

    const proto::router::HostList in_group = hostList(
        hostListRequest(proto::router::HostListRequest::MODE_FILTERED, workspace_id_, group_id));

    ASSERT_EQ(in_group.error_code(), proto::router::kErrorOk);
    ASSERT_EQ(in_group.host_size(), 1);
    EXPECT_EQ(in_group.host(0).display_name(), "in-group");
    EXPECT_EQ(in_group.total_count(), 1);
    EXPECT_EQ(in_group.group_id(), group_id);

    const proto::router::HostList at_root = hostList(
        hostListRequest(proto::router::HostListRequest::MODE_FILTERED, workspace_id_, 0));

    ASSERT_EQ(at_root.error_code(), proto::router::kErrorOk);
    ASSERT_EQ(at_root.host_size(), 1);
    EXPECT_EQ(at_root.host(0).display_name(), "at-root");
}

//--------------------------------------------------------------------------------------------------
// A negative group_id takes the whole workspace, groups and root alike.
TEST_F(HostListTest, FilteredListTakesEveryGroupOfTheWorkspace)
{
    qint64 group_id = -1;
    ASSERT_EQ(groups_.add(workspace_id_, 0, "servers", std::string_view(), &group_id), proto::router::kErrorOk);

    ASSERT_NE(addHostTo("hash-1", workspace_id_, group_id, "in-group"), kInvalidHostId);
    ASSERT_NE(addHostTo("hash-2", workspace_id_, 0, "at-root"), kInvalidHostId);
    ASSERT_NE(addHost("hash-3"), kInvalidHostId); // Unassigned.

    const proto::router::HostList list = hostList(
        hostListRequest(proto::router::HostListRequest::MODE_FILTERED, workspace_id_, -1));

    ASSERT_EQ(list.error_code(), proto::router::kErrorOk);
    EXPECT_EQ(list.host_size(), 2);
    EXPECT_EQ(list.total_count(), 2);
}

//--------------------------------------------------------------------------------------------------
// Without a workspace such a request would list every host of the router, which is what MODE_ALL
// is for and only an administrator may ask.
TEST_F(HostListTest, AnyGroupWithoutWorkspaceIsRejected)
{
    ASSERT_NE(addHostTo("hash-1", workspace_id_, 0, "first"), kInvalidHostId);

    const proto::router::HostList list =
        hostList(hostListRequest(proto::router::HostListRequest::MODE_FILTERED, 0, -1));

    EXPECT_EQ(list.error_code(), proto::router::kErrorInvalidRequest);
    EXPECT_EQ(list.host_size(), 0);
}

//--------------------------------------------------------------------------------------------------
// The hosts no workspace claimed are the pool an administrator picks from, and nobody else sees it.
TEST_F(HostListTest, UnassignedHostsAreListedForAdminOnly)
{
    ASSERT_NE(addHostTo("hash-1", workspace_id_, 0, "assigned"), kInvalidHostId);
    ASSERT_NE(addHost("hash-2"), kInvalidHostId);

    const proto::router::HostList list =
        hostList(hostListRequest(proto::router::HostListRequest::MODE_FILTERED, 0, 0));

    ASSERT_EQ(list.error_code(), proto::router::kErrorOk);
    EXPECT_EQ(list.host_size(), 1);
    EXPECT_EQ(list.total_count(), 1);

    const RouterUser client = addUser("client", proto::router::SESSION_TYPE_OPERATOR);
    ASSERT_TRUE(client.isValid());
    setCaller(client, proto::router::SESSION_TYPE_OPERATOR);

    EXPECT_EQ(hostList(hostListRequest(proto::router::HostListRequest::MODE_FILTERED, 0, 0))
                  .error_code(),
              proto::router::kErrorAccessDenied);
}

//--------------------------------------------------------------------------------------------------
// The page is the window the client asked for, but the count is the whole scope - that is what
// drives its pagination.
TEST_F(HostListTest, PaginationReturnsWindowAndFullCount)
{
    ASSERT_NE(addHostTo("hash-1", workspace_id_, 0, "first"), kInvalidHostId);
    ASSERT_NE(addHostTo("hash-2", workspace_id_, 0, "second"), kInvalidHostId);
    ASSERT_NE(addHostTo("hash-3", workspace_id_, 0, "third"), kInvalidHostId);

    proto::router::HostListRequest request =
        hostListRequest(proto::router::HostListRequest::MODE_ALL, 0, 0);
    request.set_offset(1);
    request.set_count(2);

    const proto::router::HostList list = hostList(request);

    EXPECT_EQ(list.error_code(), proto::router::kErrorOk);
    EXPECT_EQ(list.host_size(), 2);
    EXPECT_EQ(list.total_count(), 3);
}

//--------------------------------------------------------------------------------------------------
// A malformed or oversized page is refused instead of being clamped, and the count of the failed
// reply is dropped with the list.
TEST_F(HostListTest, InvalidPaginationIsRejectedWithoutCount)
{
    ASSERT_NE(addHostTo("hash-1", workspace_id_, 0, "first"), kInvalidHostId);

    proto::router::HostListRequest request =
        hostListRequest(proto::router::HostListRequest::MODE_ALL, 0, 0);
    request.set_offset(-1);
    request.set_count(10);

    const proto::router::HostList negative = hostList(request);
    EXPECT_EQ(negative.error_code(), proto::router::kErrorInvalidRequest);
    EXPECT_EQ(negative.host_size(), 0);
    EXPECT_EQ(negative.total_count(), 0);

    request.set_offset(0);
    request.set_count(proto::router::kMaxHostPageSize + 1);

    const proto::router::HostList huge = hostList(request);
    EXPECT_EQ(huge.error_code(), proto::router::kErrorInvalidRequest);
    EXPECT_EQ(huge.total_count(), 0);
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostListTest, UnknownHostListModeIsInvalidRequest)
{
    const proto::router::HostList list =
        hostList(hostListRequest(proto::router::HostListRequest::MODE_UNKNOWN, 0, 0));

    EXPECT_EQ(list.error_code(), proto::router::kErrorInvalidRequest);
    EXPECT_EQ(list.host_size(), 0);
}

//--------------------------------------------------------------------------------------------------
// A request that names no page is refused in either mode. The whole point of the page is that the
// size of a reply never follows the size of the database: a reply the channel cannot carry is not
// sent but ends the session, so a client that forgot to page has to hear about it.
TEST_F(HostListTest, ListWithoutAPageIsRejected)
{
    ASSERT_NE(addHostTo("hash-1", workspace_id_, 0, "first"), kInvalidHostId);

    for (const auto mode : { proto::router::HostListRequest::MODE_ALL,
                             proto::router::HostListRequest::MODE_FILTERED })
    {
        proto::router::HostListRequest request = hostListRequest(mode, workspace_id_, 0);
        request.set_offset(0);
        request.set_count(0);

        const proto::router::HostList list = hostList(request);

        EXPECT_EQ(list.error_code(), proto::router::kErrorInvalidRequest) << mode;
        EXPECT_EQ(list.host_size(), 0) << mode;
        EXPECT_EQ(list.total_count(), 0) << mode;
    }
}

//--------------------------------------------------------------------------------------------------
// Every field of the filter narrows the list on its own, and the count follows the filter so the
// pagination of the client covers only the matching hosts.
TEST_F(HostListTest, EachFilterFieldNarrowsModeAll)
{
    const qint64 other_id = addWorkspace("beta");
    ASSERT_GT(other_id, 0);

    const HostId first = addHostTo("hash-1", workspace_id_, 0, "first");
    const HostId second = addHost("hash-2"); // Unassigned.
    const HostId third = addHostTo("hash-3", other_id, 0, "third");
    ASSERT_NE(first, kInvalidHostId);
    ASSERT_NE(second, kInvalidHostId);
    ASSERT_NE(third, kInvalidHostId);

    ASSERT_TRUE(setHostInfo(first, "x86_64", "3.0.3", "Windows 11", "192.168.1.10"));
    ASSERT_TRUE(setHostInfo(second, "arm64", "3.0.4", "Ubuntu 24.04", "10.0.0.5"));
    ASSERT_TRUE(setHostInfo(third, "x86_64", "3.0.4", "Windows 11", "192.168.2.20"));

    struct TestCase
    {
        const char* what;
        proto::router::HostFilter filter;
        std::set<quint64> expected;
    };

    std::vector<TestCase> cases(6);

    cases[0].what = "workspace";
    cases[0].filter.add_workspace_id(workspace_id_);
    cases[0].expected = { first };

    cases[1].what = "no workspace";
    cases[1].filter.add_workspace_id(0);
    cases[1].expected = { second };

    cases[2].what = "address";
    cases[2].filter.set_address("192.168.");
    cases[2].expected = { first, third };

    cases[3].what = "os_name";
    cases[3].filter.set_os_name("ubuntu");
    cases[3].expected = { second };

    cases[4].what = "version";
    cases[4].filter.set_version("3.0.4");
    cases[4].expected = { second, third };

    cases[5].what = "cpu_arch";
    cases[5].filter.set_cpu_arch("x86");
    cases[5].expected = { first, third };

    for (const TestCase& test_case : cases)
    {
        const proto::router::HostList list = filteredHostList(test_case.filter);

        ASSERT_EQ(list.error_code(), proto::router::kErrorOk) << test_case.what;
        EXPECT_EQ(hostIds(list), test_case.expected) << test_case.what;
        EXPECT_EQ(list.total_count(), qint64(test_case.expected.size())) << test_case.what;
    }
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostListTest, FilterFieldsAreCombinedWithAndWorkspacesWithOr)
{
    const qint64 other_id = addWorkspace("beta");
    ASSERT_GT(other_id, 0);

    const HostId first = addHostTo("hash-1", workspace_id_, 0, "first");
    const HostId second = addHostTo("hash-2", other_id, 0, "second");
    const HostId third = addHost("hash-3"); // Unassigned.
    ASSERT_NE(first, kInvalidHostId);
    ASSERT_NE(second, kInvalidHostId);
    ASSERT_NE(third, kInvalidHostId);

    ASSERT_TRUE(setHostInfo(first, "x86_64", "3.0.3", "Windows 11", "192.168.1.10"));
    ASSERT_TRUE(setHostInfo(second, "arm64", "3.0.4", "Ubuntu 24.04", "10.0.0.5"));
    ASSERT_TRUE(setHostInfo(third, "x86_64", "3.0.4", "Windows 11", "192.168.2.20"));

    proto::router::HostFilter filter;
    filter.add_workspace_id(workspace_id_);
    filter.add_workspace_id(other_id);

    const proto::router::HostList both = filteredHostList(filter);
    ASSERT_EQ(both.error_code(), proto::router::kErrorOk);
    EXPECT_EQ(hostIds(both), std::set<quint64>({ first, second }));
    EXPECT_EQ(both.total_count(), 2);

    filter.set_os_name("Windows");

    const proto::router::HostList narrowed = filteredHostList(filter);
    ASSERT_EQ(narrowed.error_code(), proto::router::kErrorOk);
    EXPECT_EQ(hostIds(narrowed), std::set<quint64>({ first }));
    EXPECT_EQ(narrowed.total_count(), 1);
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostListTest, InvalidFilterIsRejectedWithoutCount)
{
    ASSERT_NE(addHostTo("hash-1", workspace_id_, 0, "first"), kInvalidHostId);

    proto::router::HostFilter at_limit;
    for (int i = 0; i < proto::router::kMaxHostFilterWorkspaces; ++i)
        at_limit.add_workspace_id(i);

    EXPECT_EQ(filteredHostList(at_limit).error_code(), proto::router::kErrorOk);

    proto::router::HostFilter over_limit = at_limit;
    over_limit.add_workspace_id(proto::router::kMaxHostFilterWorkspaces);

    proto::router::HostFilter negative_workspace;
    negative_workspace.add_workspace_id(-1);

    for (const proto::router::HostFilter& filter : { over_limit, negative_workspace })
    {
        const proto::router::HostList list = filteredHostList(filter);

        EXPECT_EQ(list.error_code(), proto::router::kErrorInvalidRequest);
        EXPECT_EQ(list.host_size(), 0);
        EXPECT_EQ(list.total_count(), 0);
    }
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostListTest, FilterIsRejectedInFilteredMode)
{
    ASSERT_NE(addHostTo("hash-1", workspace_id_, 0, "first"), kInvalidHostId);

    proto::router::HostListRequest request =
        hostListRequest(proto::router::HostListRequest::MODE_FILTERED, workspace_id_, 0);
    request.mutable_filter()->set_version("3.0.3");

    const proto::router::HostList list = hostList(request);

    EXPECT_EQ(list.error_code(), proto::router::kErrorInvalidRequest);
    EXPECT_EQ(list.host_size(), 0);
    EXPECT_EQ(list.total_count(), 0);
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostListTest, FilteredListFollowsTheSort)
{
    const HostId zulu = addHostTo("hash-1", workspace_id_, 0, "zulu");
    const HostId alpha = addHostTo("hash-2", workspace_id_, 0, "alpha");
    ASSERT_NE(zulu, kInvalidHostId);
    ASSERT_NE(alpha, kInvalidHostId);

    proto::router::HostListRequest request =
        hostListRequest(proto::router::HostListRequest::MODE_FILTERED, workspace_id_, 0);
    request.mutable_sort()->set_field(proto::router::HostSort::FIELD_NAME);

    const proto::router::HostList list = hostList(request);

    ASSERT_EQ(list.error_code(), proto::router::kErrorOk);
    ASSERT_EQ(list.host_size(), 2);
    EXPECT_EQ(list.host(0).host_id(), alpha);
    EXPECT_EQ(list.host(1).host_id(), zulu);
}

//--------------------------------------------------------------------------------------------------
// A full page of hosts whose every field takes the most bytes its limit allows still fits what the
// channel can carry.
// This is what picks the value of kMaxHostPageSize, and it is the assumption that quietly breaks
// once a field is added to a host record or a field limit is raised.
TEST_F(HostListTest, FullPageOfLargestHostsFitsTheChannel)
{
    // Written straight into the table: the point is the size of the reply, not the path the rows
    // took to get there.
    const QString sql = QString(
        "INSERT INTO hosts (id, key, hwid, workspace_id, group_id, display_name, computer_name, "
        "cpu_arch, version, os_name, address, comment) "
        "WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM seq WHERE n < %1) "
        "SELECT NULL, randomblob(64), 'hwid', %2, 0, "
        "substr(hex(zeroblob(96)),1,%3), substr(hex(zeroblob(64)),1,64), "
        "substr(hex(zeroblob(32)),1,32), '3.0.0.0', substr(hex(zeroblob(64)),1,64), "
        "'255.255.255.255', zeroblob(%4) FROM seq")
        .arg(proto::router::kMaxHostPageSize).arg(workspace_id_)
        .arg(proto::router::kMaxEntryNameLength * 3).arg(proto::router::kMaxCommentLength * 3);

    ASSERT_TRUE(execRaw(sql));

    proto::router::HostListRequest request =
        hostListRequest(proto::router::HostListRequest::MODE_FILTERED, workspace_id_, 0);

    proto::router::RouterToClient message;
    proto::router::HostList* list = message.mutable_host_list();
    handleHostList(db_, caller_, request, list);

    ASSERT_EQ(list->error_code(), proto::router::kErrorOk);
    ASSERT_EQ(list->host_size(), proto::router::kMaxHostPageSize);

    EXPECT_LE(serialize(message).size(), qsizetype(TcpChannel::kMaxMessageSize));
}

//--------------------------------------------------------------------------------------------------
// Search is scoped to the workspaces of the caller regardless of its session type: a host of a
// workspace the user is not a member of must not surface through it.
TEST_F(HostListTest, SearchIsScopedToAccessibleWorkspaces)
{
    const RouterUser client = addUser("client",
                                      proto::router::SESSION_TYPE_OPERATOR);
    ASSERT_TRUE(client.isValid());

    const qint64 other_id = addWorkspace("beta");
    ASSERT_GT(other_id, 0);

    ASSERT_NE(addHostTo("hash-1", workspace_id_, 0, "alpha-host"), kInvalidHostId);
    ASSERT_NE(addHostTo("hash-2", other_id, 0, "beta-host"), kInvalidHostId);

    // The admin is a member of both.
    const proto::router::HostSearchResult admin_result = searchHosts("host");
    EXPECT_EQ(admin_result.error_code(), proto::router::kErrorOk);
    EXPECT_EQ(admin_result.host_size(), 2);

    // A user without any membership sees nothing, and that is not an error.
    setCaller(client, proto::router::SESSION_TYPE_OPERATOR);

    const proto::router::HostSearchResult client_result = searchHosts("host");
    EXPECT_EQ(client_result.error_code(), proto::router::kErrorOk);
    EXPECT_EQ(client_result.host_size(), 0);
}

//--------------------------------------------------------------------------------------------------
// The operator can search by the number they dial as well as by the label.
TEST_F(HostListTest, SearchMatchesDisplayNameAndHostId)
{
    const HostId host_id = addHostTo("hash-1", workspace_id_, 0, "Accounting");
    ASSERT_NE(host_id, kInvalidHostId);

    const proto::router::HostSearchResult by_name = searchHosts("count");
    ASSERT_EQ(by_name.error_code(), proto::router::kErrorOk);
    ASSERT_EQ(by_name.host_size(), 1);
    EXPECT_EQ(by_name.host(0).host_id(), host_id);

    const proto::router::HostSearchResult by_id =
        searchHosts(QString::number(static_cast<quint64>(host_id)));
    ASSERT_EQ(by_id.error_code(), proto::router::kErrorOk);
    ASSERT_EQ(by_id.host_size(), 1);
    EXPECT_EQ(by_id.host(0).host_id(), host_id);
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostListTest, SearchMatchesComment)
{
    const HostId host_id = addHost("hash-1");
    ASSERT_NE(host_id, kInvalidHostId);
    ASSERT_EQ(hosts_.modify(host_id, findHost(host_id).revision(), workspace_id_, 0, "Office",
                            "Second Floor"), proto::router::kErrorOk);

    const proto::router::HostSearchResult result = searchHosts("second");
    ASSERT_EQ(result.error_code(), proto::router::kErrorOk);
    ASSERT_EQ(result.host_size(), 1);
    EXPECT_EQ(result.host(0).host_id(), host_id);
    EXPECT_EQ(result.total_count(), 1);
}

//--------------------------------------------------------------------------------------------------
// The search answers with the page that was asked for and with the number of matches in the whole
// scope, so the client can walk the rest instead of being handed a silently cut list.
TEST_F(HostListTest, SearchReturnsWindowAndFullCount)
{
    ASSERT_NE(addHostTo("hash-1", workspace_id_, 0, "host-a"), kInvalidHostId);
    ASSERT_NE(addHostTo("hash-2", workspace_id_, 0, "host-b"), kInvalidHostId);
    ASSERT_NE(addHostTo("hash-3", workspace_id_, 0, "host-c"), kInvalidHostId);

    proto::router::HostSearchRequest request;
    request.set_query("host");
    request.set_offset(1);
    request.set_count(2);

    proto::router::HostSearchResult result;
    handleHostSearch(db_, caller_, request, &result);

    EXPECT_EQ(result.error_code(), proto::router::kErrorOk);
    ASSERT_EQ(result.host_size(), 2);
    EXPECT_EQ(result.host(0).display_name(), "host-b");
    EXPECT_EQ(result.host(1).display_name(), "host-c");
    EXPECT_EQ(result.total_count(), 3);
}

//--------------------------------------------------------------------------------------------------
TEST_F(HostListTest, SearchWithATooLongQueryIsRejected)
{
    ASSERT_NE(addHostTo("hash-1", workspace_id_, 0, "host-a"), kInvalidHostId);

    const QString at_limit(static_cast<qsizetype>(proto::router::kMaxHostQueryLength), QChar(0x0410));
    EXPECT_EQ(searchHosts(at_limit).error_code(), proto::router::kErrorOk);

    const proto::router::HostSearchResult result = searchHosts(at_limit + QChar(0x0410));
    EXPECT_EQ(result.error_code(), proto::router::kErrorInvalidRequest);
    EXPECT_EQ(result.host_size(), 0);
    EXPECT_EQ(result.total_count(), 0);
}

//--------------------------------------------------------------------------------------------------
// The search is bounded by the same rule as the list, and a refused request carries neither
// matches nor a count.
TEST_F(HostListTest, SearchWithAnInvalidPageIsRejected)
{
    ASSERT_NE(addHostTo("hash-1", workspace_id_, 0, "host-a"), kInvalidHostId);

    proto::router::HostSearchRequest request;
    request.set_query("host");

    proto::router::HostSearchResult no_page;
    handleHostSearch(db_, caller_, request, &no_page);

    EXPECT_EQ(no_page.error_code(), proto::router::kErrorInvalidRequest);
    EXPECT_EQ(no_page.host_size(), 0);
    EXPECT_EQ(no_page.total_count(), 0);

    request.set_offset(0);
    request.set_count(proto::router::kMaxHostPageSize + 1);

    proto::router::HostSearchResult huge;
    handleHostSearch(db_, caller_, request, &huge);

    EXPECT_EQ(huge.error_code(), proto::router::kErrorInvalidRequest);
    EXPECT_EQ(huge.total_count(), 0);
}
