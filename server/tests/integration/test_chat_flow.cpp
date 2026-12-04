#include "protocol/Protocol.h"
#include "TestClient.h"
#include "TestSupport.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

//用两个账号覆盖消息发送、已读、撤回和历史分页。

using namespace integration;

namespace {

Json::Value SendText(ChatClient& user, int peer, Json::Int64 thread, const std::string& content,
    const std::string& key = RunId())
{
	Json::Value messages(Json::arrayValue);
	messages.append(Object({{"msgid", key}, {"content", content}})); //追加到这批消息。
	const auto reply = user.Request(ID_TEXT_CHAT_MSG_REQ, Object({
	                                                          {"fromuid", user.Uid()},
	                                                          {"touid", peer},
	                                                          {"thread_id", thread},
	                                                          {"text_array", messages},
	                                                      }));
	CHECK_EQ(reply["text_array"].size(), 1U); //检查本地记录保留的消息条数。
	const auto& sent = reply["text_array"][0];
	CHECK_EQ(sent["msgid"].asString(), key);
	CHECK(sent["message_id"].asInt64() > 0);
	return sent;
}

void CheckFriendSettings(ChatClient& user, int peer, const Json::Value& expected)
{
	const auto page = user.Request(ID_LIST_FRIENDS_REQ, Object({{"after_uid", peer - 1}}));
	const auto& friends = page["friends"];
	const auto entry = std::find_if(friends.begin(), friends.end(), [peer](const auto& item) {
		return item["uid"].asInt() == peer;
	});
	CHECK(entry != friends.end());
	CHECK((*entry)["back"] == expected["back"]);
	CHECK((*entry)["tags"] == expected["tags"]);
}

void AddFriendsWithSettings(ChatClient& applicant, ChatClient& approver)
{
	const auto profile = applicant.Request(
	    ID_SEARCH_USER_REQ, Object({{"uid", std::to_string(approver.Uid())}}));
	if (profile["relation"].asInt() == 1)
		return; //有现成好友关系时直接走消息测试，保留测试账号原有备注和标签。

	Json::Value applicantTags(Json::arrayValue);
	applicantTags.append("同事");
	Json::Value approverTags(Json::arrayValue);
	approverTags.append("同学");
	const auto apply = Object({{"uid", applicant.Uid()}, {"touid", approver.Uid()},
	    {"applyname", "CTest"}, {"bakname", "项目搭档"}, {"tags", applicantTags}});
	const auto approve = Object({{"fromuid", approver.Uid()}, {"touid", applicant.Uid()},
	    {"back", "老同学"}, {"tags", approverTags}});
	applicant.Request(ID_ADD_FRIEND_REQ, apply);
	const auto reply = approver.Request(ID_AUTH_FRIEND_REQ, approve);
	const auto notice = applicant.Wait(ID_NOTIFY_AUTH_FRIEND_REQ);
	CHECK_EQ(reply["back"].asString(), "老同学");
	CHECK(reply["tags"] == approverTags);
	CHECK_EQ(notice["back"].asString(), "项目搭档");
	CHECK(notice["tags"] == applicantTags);
	CheckFriendSettings(approver, applicant.Uid(), reply);
	CheckFriendSettings(applicant, approver.Uid(), notice);

	//一方删除后重新申请，留在对方关系里的备注和标签仍应出现在通过回包里。
	applicant.Request(ID_DELETE_FRIEND_REQ, Object({{"touid", approver.Uid()}}));
	applicant.Request(ID_ADD_FRIEND_REQ, apply);
	const auto readded = approver.Request(ID_AUTH_FRIEND_REQ,
	    Object({{"fromuid", approver.Uid()}, {"touid", applicant.Uid()}, {"back", ""}}));
	const auto restored = applicant.Wait(ID_NOTIFY_AUTH_FRIEND_REQ);
	CHECK(readded["back"] == reply["back"]);
	CHECK(readded["tags"] == reply["tags"]);
	CHECK(restored["tags"] == notice["tags"]);
	CHECK(readded["thread_id"] == reply["thread_id"]); //重新添加保留同一会话。
}

void ChatFlow()
{
	const auto settings = Settings::Read();
	const auto account = Login(settings.gate, settings.user);
	const auto resume = GateRequest(settings.gate, "/resume_chat",
	    Object({
	        {"uid", account.uid},
	        {"token", account.token},
	    }));
	CHECK_EQ(resume["error"].asInt(), 0);
	CHECK(!resume["host"].asString().empty());
	ChatClient sender(account);
	ChatClient reader(Login(settings.gate, settings.peer));
	AddFriendsWithSettings(sender, reader);
	const auto thread = sender
	                        .Request(ID_CREATE_PRIVATE_CHAT_REQ, Object({
	                                                                 {"fromuid", sender.Uid()},
	                                                                 {"touid", reader.Uid()},
	                                                             }))["thread_id"]
	                        .asInt64();
	CHECK(thread > 0);
	sender.Request(ID_HEART_BEAT_REQ, Object({{"fromuid", sender.Uid()}}));

	const auto beforeChanges = ChatHistory(sender, thread, 0, true)["text_array"];
	const auto changesCursor =
	    beforeChanges.empty() ? 0 : beforeChanges[beforeChanges.size() - 1]["change_seq"].asInt64();
	const auto key = RunId();
	const auto id =
	    SendText(sender, reader.Uid(), thread, "CTest message", key)["message_id"].asInt64();
	const auto delivered = reader.Wait(ID_NOTIFY_TEXT_CHAT_MSG_REQ);
	CHECK_EQ(delivered["thread_id"].asInt64(), thread);
	CHECK_EQ(delivered["text_array"][0]["message_id"].asInt64(), id);
	const auto duplicate = SendText(sender, reader.Uid(), thread, "different body", key);
	CHECK_EQ(duplicate["message_id"].asInt64(), id);
	CHECK_EQ(duplicate["content"].asString(), "CTest message");
	const auto hint = reader.Request(ID_HEART_BEAT_REQ, Object({
	                                                        {"fromuid", reader.Uid()},
	                                                        {"sync_after", Json::Int64(0)},
	                                                    }))["sync_threads"];
	CHECK(std::any_of(hint.begin(), hint.end(), [&](const Json::Value& item) {
		return item["thread_id"].asInt64() == thread && item["message_id"].asInt64() == id;
	}));
	const auto snapshot = reader.Request(ID_LOAD_CHAT_THREAD_REQ, Object({
	                                                                  {"fromuid", reader.Uid()},
	                                                                  {"thread_id", Json::Int64(0)},
	                                                              }))["thread_list"];
	CHECK(std::any_of(snapshot.begin(), snapshot.end(), [&](const Json::Value& item) {
		return item["thread_id"].asInt64() == thread && item["is_friend"].asBool() &&
		       item["preview"]["text"].asString() == "CTest message";
	}));

	const auto cursor = Object({{"thread_id", thread}, {"message_id", id}});
	const auto ack = reader.Request(ID_MARK_READ_REQ, cursor);
	CHECK_EQ(ack["message_id"].asInt64(), id);
	const auto receipt = sender.Wait(ID_NOTIFY_MSG_READ);
	CHECK_EQ(receipt["uid"].asInt(), reader.Uid());
	CHECK_EQ(receipt["thread_id"].asInt64(), thread);
	CHECK_EQ(receipt["message_id"].asInt64(), id);
	CHECK(ChatHistory(sender, thread, id - 1)["text_array"][0]["read"].asBool());

	reader.Request(ID_MARK_READ_REQ, cursor);
	sender.Request(ID_RECALL_MSG_REQ, Object({{"message_id", id}}));
	const auto recalled = reader.Wait(ID_NOTIFY_MSG_RECALLED);
	CHECK_EQ(recalled["message_id"].asInt64(), id);
	CHECK(ChatHistory(sender, thread, id - 1)["text_array"][0]["recalled"].asBool());
	const auto changes = ChatHistory(reader, thread, changesCursor, true)["text_array"];
	CHECK_EQ(changes[0]["message_id"].asInt64(), id);
	CHECK(changes[0]["recalled"].asBool());

	//长消息跨越响应帧上限后，客户端用最后一条消息号继续取页。
	std::vector<Json::Int64> sent;
	for (int n = 0; n < 12; ++n)
		sent.push_back(
		    SendText(sender, reader.Uid(), thread, std::string(6500, 'x'))["message_id"].asInt64());
	const auto firstPage = ChatHistory(sender, thread, id);
	CHECK(firstPage["load_more"].asBool());
	const auto& firstItems = firstPage["text_array"];
	CHECK(!firstItems.empty() && firstItems.size() < sent.size()); //检查本地记录保留的消息条数。
	const auto secondPage =
	    ChatHistory(sender, thread, firstItems[firstItems.size() - 1]["message_id"].asInt64());
	CHECK(!secondPage["load_more"].asBool());

	std::vector<Json::Int64> loaded;
	for (const auto* page : {&firstPage, &secondPage}) {
		for (const auto& message : (*page)["text_array"]) {
			CHECK_EQ(message["content"].asString().size(), std::size_t{6500});
			loaded.push_back(message["message_id"].asInt64());
		}
	}
	CHECK(loaded == sent);
	sender.Request(ID_LOGOUT_REQ, Object({}));
	reader.Request(ID_LOGOUT_REQ, Object({}));
}

} // namespace

int main()
{
	//注册并运行这个测试目标中的用例，由测试进程返回通过或失败。
	return test::Run({{"private message, read receipt, recall and history", ChatFlow}});
}
