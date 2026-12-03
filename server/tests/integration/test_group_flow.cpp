#include "protocol/Protocol.h"
#include "TestClient.h"
#include "TestSupport.h"
#include "util/Defer.h"

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <string>

//从建群通知到群主转让和解散，核对客户端能收到的回包与历史一致。

using namespace integration;

namespace {

void SoloGroupCreation()
{
	const auto settings = Settings::Read();
	ChatClient owner(Login(settings.gate, settings.user));
	const auto created =
	    owner.Request(ID_CREATE_GROUP_REQ, Object({
	                                           {"fromuid", owner.Uid()},
	                                           {"name", "ctest-solo-" + RunId().substr(0, 10)},
	                                           {"members", Json::Value(Json::arrayValue)},
	                                       }));
	const auto thread = created["thread_id"].asInt64(); //读取会话编号。
	CHECK(thread > 0);
	Defer cleanup([&] {
		try {
			GroupAction(owner, thread, "dismiss");
		} catch (const std::exception& error) {
			std::cerr << "Could not dismiss test group " << thread << ": " << error.what() << '\n';
		}
	});

	const auto notification = owner.Wait(ID_NOTIFY_GROUP_CHANGED);
	CHECK_EQ(notification["thread_id"].asInt64(), thread);
	CHECK_EQ(notification["event"].asString(), "message");
	const auto live = notification["message"];
	CHECK(!live["msgid"].asString().empty());
	const auto history = ChatHistory(owner, thread, 0)["text_array"];
	CHECK_EQ(history.size(), 1U);
	CHECK_EQ(history[0]["message_id"].asInt64(), live["message_id"].asInt64());
	CHECK_EQ(history[0]["msgid"].asString(), live["msgid"].asString());
}

void GroupFlow()
{
	const auto settings = Settings::Read();
	const auto ownerAccount = Login(settings.gate, settings.user);
	const auto memberAccount = Login(settings.gate, settings.peer);
	ChatClient owner(ownerAccount);
	ChatClient member(memberAccount);
	EnsureFriends(owner, member);
	const auto name = "ctest-" + RunId().substr(0, 10);
	const auto created = CreateGroup(owner, member.Uid(), name);
	const auto thread = created["thread_id"].asInt64(); //读取会话编号。
	CHECK(thread > 0);
	auto dismiss = [&](ChatClient& user, int error = 0) {
		GroupAction(user, thread, "dismiss", error);
	};
	bool active = true;
	auto* currentOwner = &owner;
	Defer cleanup([&] {
		if (active) {
			try {
				dismiss(*currentOwner);
			} catch (const std::exception& error) {
				std::cerr << "Could not dismiss test group " << thread << ": " << error.what()
				          << '\n';
			}
		}
	});
	CHECK_EQ(created["group"]["my_role"].asInt(), 2);
	const auto closeRequest = Object({
	    {"uid", ownerAccount.uid},
	    {"token", ownerAccount.token},
	    {"passwd", settings.user.password},
	});
	if (settings.closeDisposableUser) {
		const auto blocked = GateRequest(settings.gate, "/close_account", closeRequest);
		CHECK_EQ(blocked["error"].asInt(), ErrorCodes::OwnsActiveGroups);
		CHECK(std::any_of(blocked["groups"].begin(), blocked["groups"].end(),
		    [&](const Json::Value& group) { return group["thread_id"].asInt64() == thread; }));
	}

	dismiss(member, ErrorCodes::GroupDenied);
	owner.Request(ID_GROUP_MEMBER_OP_REQ, Object({
	                                          {"fromuid", owner.Uid()},
	                                          {"thread_id", thread},
	                                          {"action", "set_admin"},
	                                          {"target", member.Uid()},
	                                      }));
	auto getInfo = [&](ChatClient& user, int error = 0) {
		return user.Request(ID_GET_GROUP_INFO_REQ,
		    Object({
		        {"fromuid", user.Uid()},
		        {"thread_id", thread},
		    }),
		    error);
	};
	CHECK_EQ(getInfo(member)["group"]["my_role"].asInt(), 1);
	const auto invalidMute = member.Request(ID_UPDATE_GROUP_REQ,
	    Object({
	        {"fromuid", member.Uid()},
	        {"thread_id", thread},
	        {"action", "mute"},
	        {"value", "unknown"},
	        {"request_id", 41},
	    }),
	    ErrorCodes::Error_Json);
	CHECK_EQ(invalidMute["request_id"].asInt64(), 41);
	const auto muted = member.Request(ID_UPDATE_GROUP_REQ, Object({
	                                                         {"fromuid", member.Uid()},
	                                                         {"thread_id", thread},
	                                                         {"action", "mute"},
	                                                         {"value", "1"},
	                                                         {"request_id", 42},
	                                                     }));
	CHECK_EQ(muted["request_id"].asInt64(), 42);
	CHECK(getInfo(member)["group"]["muted"].asBool());
	CHECK(!getInfo(owner)["group"]["muted"].asBool());
	const auto renamed = name + "-renamed";
	member.Request(ID_UPDATE_GROUP_REQ, Object({
	                                        {"fromuid", member.Uid()},
	                                        {"thread_id", thread},
	                                        {"action", "name"},
	                                        {"value", renamed},
	                                    }));
	const auto info = getInfo(owner);
	CHECK_EQ(info["group"]["name"].asString(), renamed);
	CHECK_EQ(info["members"].size(), 2U); //检查本地记录保留的消息条数。

	Json::Value text(Json::arrayValue);
	text.append(Object({{"msgid", RunId()}, {"content", "CTest group message"}})); //追加到消息正文。
	const auto sent = owner.Request(ID_TEXT_CHAT_MSG_REQ, Object({
	                                                          {"fromuid", owner.Uid()},
	                                                          {"touid", 0},
	                                                          {"thread_id", thread},
	                                                          {"thread_type", 2},
	                                                          {"text_array", text},
	                                                      }));
	const auto id = sent["text_array"][0]["message_id"].asInt64();
	CHECK(id > 0);
	const auto history = member.Request(ID_LOAD_CHAT_MSG_REQ, Object({
	                                                              {"fromuid", member.Uid()},
	                                                              {"thread_id", thread},
	                                                              {"message_id", id - 1},
	                                                          }));
	CHECK_EQ(history["text_array"][0]["message_id"].asInt64(), id);

	owner.Request(ID_GROUP_MEMBER_OP_REQ, Object({
	                                          {"fromuid", owner.Uid()},
	                                          {"thread_id", thread},
	                                          {"action", "transfer_owner"},
	                                          {"target", member.Uid()},
	                                      }));
	currentOwner = &member;
	CHECK_EQ(getInfo(member)["group"]["my_role"].asInt(), 2);
	CHECK_EQ(getInfo(owner)["group"]["my_role"].asInt(), 0);
	dismiss(owner, ErrorCodes::GroupDenied);
	if (settings.closeDisposableUser) {
		const auto privateThread =
		    member
		        .Request(ID_CREATE_PRIVATE_CHAT_REQ, Object({
		                                                 {"fromuid", member.Uid()},
		                                                 {"touid", owner.Uid()},
		                                             }))["thread_id"]
		        .asInt64();
		CHECK(privateThread > 0);
		Json::Value privateText(Json::arrayValue);
		privateText.append(
		    Object({{"msgid", RunId()}, {"content", "History survives account closure"}}));
		const auto privateMessage =
		    owner
		        .Request(ID_TEXT_CHAT_MSG_REQ, Object({
		                                           {"fromuid", owner.Uid()},
		                                           {"touid", member.Uid()},
		                                           {"thread_id", privateThread},
		                                           {"text_array", privateText},
		                                       }))["text_array"][0]["message_id"]
		        .asInt64();
		CHECK(privateMessage > 0);
		auto finalRequest = closeRequest;
		const auto assertTokenRevoked = [&] {
			const auto resume = GateRequest(settings.gate, "/resume_chat",
			    Object({
			        {"uid", ownerAccount.uid},
			        {"token", ownerAccount.token},
			    }));
			CHECK_EQ(resume["error"].asInt(), ErrorCodes::TokenInvalid);
		};
		if (const char* code = std::getenv("YUNJIAN_TEST_RESET_CODE")) {
			const char* name = std::getenv("YUNJIAN_TEST_RESET_NAME");
			CHECK(name != nullptr);
			const auto resetRequest = Object({{"email", settings.user.email}, {"user", name},
			    {"passwd", settings.user.password}, {"verifycode", code}});
			CHECK_EQ(GateRequest(settings.gate, "/reset_pwd", resetRequest)["error"].asInt(), 0);
			CHECK_EQ(owner.Wait(ID_NOTIFY_OFF_LINE_REQ)["reason"].asInt(), 2);
			assertTokenRevoked();
			CHECK_EQ(GateRequest(settings.gate, "/reset_pwd", resetRequest)["error"].asInt(),
			    ErrorCodes::VerifyExpired);
			finalRequest["token"] = Login(settings.gate, settings.user).token;
		}
		CHECK_EQ(GateRequest(settings.gate, "/close_account", finalRequest)["error"].asInt(), 0);
		assertTokenRevoked();
		const auto profile = member.Request(ID_GET_PROFILE_REQ, Object({
		                                                            {"fromuid", member.Uid()},
		                                                            {"touid", owner.Uid()},
		                                                        }));
		CHECK(profile["account_closed"].asBool());
		const auto retained = ChatHistory(member, privateThread, privateMessage - 1)["text_array"];
		CHECK_EQ(retained[0]["content"].asString(), "History survives account closure");
		const auto sync = member.Request(ID_HEART_BEAT_REQ, Object({
		                                                        {"fromuid", member.Uid()},
		                                                        {"sync_after", Json::Int64(0)},
		                                                    }))["sync_threads"];
		CHECK(std::any_of(sync.begin(), sync.end(), [&](const Json::Value& item) {
			return item["thread_id"].asInt64() == privateThread &&
			       item["closed_peer"].asInt() == owner.Uid();
		}));
		member.Request(ID_SEARCH_USER_REQ, Object({{"uid", std::to_string(owner.Uid())}}),
		    ErrorCodes::UidInvalid);
		member.Request(ID_ADD_FRIEND_REQ,
		    Object({
		        {"uid", member.Uid()},
		        {"touid", owner.Uid()},
		        {"applyname", "CTest"},
		        {"bakname", ""},
		    }),
		    ErrorCodes::AccountClosed);
		const auto login = GateRequest(settings.gate, "/user_login",
		    Object({
		        {"email", settings.user.email},
		        {"passwd", settings.user.password},
		    }));
		CHECK(login["error"].asInt() != 0);
	}
	dismiss(member);
	active = false;
	getInfo(member, ErrorCodes::GroupNotFound);
}

} // namespace

int main()
{
	//注册并运行这个测试目标中的用例，由测试进程返回通过或失败。
	return test::Run({{"solo group creation delivers one system message", SoloGroupCreation},
	    {"group membership, permissions, history and dismissal", GroupFlow}});
}
