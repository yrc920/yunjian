#include "TestClient.h"
#include "TestSupport.h"
#include "protocol/const.h"
#include "util/Defer.h"

using namespace integration;

namespace {

void GroupFlow()
{
    const auto settings = Settings::Read();
    ChatClient owner(Login(settings.gate, settings.user));
    ChatClient member(Login(settings.gate, settings.peer));
    EnsureFriends(owner, member);
    const auto name = "ctest-" + RunId().substr(0, 10);
    Json::Value members(Json::arrayValue);
    members.append(member.Uid());
    const auto created = owner.Request(ID_CREATE_GROUP_REQ, Object({
        {"fromuid", owner.Uid()}, {"name", name}, {"members", members},
    }));
    const auto thread = created["thread_id"].asInt64();
    CHECK(thread > 0);
    auto dismiss = [&](ChatClient& user, int error = 0) {
        user.Request(ID_GROUP_MEMBER_OP_REQ, Object({
            {"fromuid", user.Uid()}, {"thread_id", thread}, {"action", "dismiss"},
        }), error);
    };
    bool active = true;
    Defer cleanup([&] {
        if (active) {
            try {
                dismiss(owner);
            } catch (const std::exception& error) {
                std::cerr << "Could not dismiss test group " << thread << ": " << error.what() << '\n';
            }
        }
    });
    CHECK_EQ(created["group"]["my_role"].asInt(), 2);

    dismiss(member, ErrorCodes::GroupDenied);
    owner.Request(ID_GROUP_MEMBER_OP_REQ, Object({
        {"fromuid", owner.Uid()}, {"thread_id", thread}, {"action", "set_admin"}, {"target", member.Uid()},
    }));
    auto getInfo = [&](ChatClient& user, int error = 0) {
        return user.Request(ID_GET_GROUP_INFO_REQ, Object({
            {"fromuid", user.Uid()}, {"thread_id", thread},
        }), error);
    };
    CHECK_EQ(getInfo(member)["group"]["my_role"].asInt(), 1);
    const auto renamed = name + "-renamed";
    member.Request(ID_UPDATE_GROUP_REQ, Object({
        {"fromuid", member.Uid()}, {"thread_id", thread}, {"action", "name"}, {"value", renamed},
    }));
    const auto info = getInfo(owner);
    CHECK_EQ(info["group"]["name"].asString(), renamed);
    CHECK_EQ(info["members"].size(), 2U);

    Json::Value text(Json::arrayValue);
    text.append(Object({{"msgid", RunId()}, {"content", "CTest group message"}}));
    const auto sent = owner.Request(ID_TEXT_CHAT_MSG_REQ, Object({
        {"fromuid", owner.Uid()}, {"touid", 0}, {"thread_id", thread},
        {"thread_type", 2}, {"text_array", text},
    }));
    const auto id = sent["text_array"][0]["message_id"].asInt64();
    CHECK(id > 0);
    const auto history = member.Request(ID_LOAD_CHAT_MSG_REQ, Object({
        {"fromuid", member.Uid()}, {"thread_id", thread}, {"message_id", id - 1},
    }));
    CHECK_EQ(history["text_array"][0]["message_id"].asInt64(), id);

    dismiss(owner);
    active = false;
    getInfo(member, ErrorCodes::GroupNotFound);
}

} // namespace

int main()
{
    return test::Run({{"group membership, permissions, history and dismissal", GroupFlow}});
}
