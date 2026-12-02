#include "TestClient.h"

#include "protocol/JsonUtil.h"
#include "protocol/Protocol.h"
#include "ResourceServer/protocol/ResourceFrame.h"

#include <array>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http.hpp>
#include <boost/endian/conversion.hpp>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

//用实际 HTTP 和二进制帧建立测试会话。等待回复时单独保存先到的推送。

namespace integration {
namespace {

namespace asio = boost::asio;
namespace http = boost::beast::http;
namespace endian = boost::endian;
using asio::ip::tcp;

std::string Env(const char* name, const char* fallback)
{
	//优先使用本地联调指定的配置值，未设置时由调用方提供默认值。
	const char* value = std::getenv(name);
	return value && *value ? value : fallback;
}

void Connect(tcp::socket& socket, const Endpoint& endpoint)
{
	tcp::resolver resolver(socket.get_executor());
	asio::connect(socket, resolver.resolve(endpoint.host, endpoint.port));
}

Json::Value Decode(const std::string& body)
{
	Json::Value json;
	if (!JsonFromString(body, json) || !json.isObject())
		throw std::runtime_error("Expected a JSON response object");
	return json;
}

void ExpectError(const Json::Value& response, int expected, std::uint16_t id = 0)
{
	const auto& error = response["error"]; //读取错误。
	if (!error.isInt() || error.asInt() != expected) {
		throw std::runtime_error("Unexpected response for request " + std::to_string(id) +
		                         ", expected error " + std::to_string(expected) + ", received " +
		                         JsonToCompact(error));
	}
}

} // namespace

Settings Settings::Read()
{
	const auto address = Env("YUNJIAN_TEST_GATE", "127.0.0.1:8080");
	const auto separator = address.rfind(':');
	if (separator == std::string::npos || separator == 0 || separator + 1 == address.size())
		throw std::runtime_error("YUNJIAN_TEST_GATE must be host:port");
	return {
	    {address.substr(0, separator), address.substr(separator + 1)},
	    {Env("YUNJIAN_TEST_EMAIL", "456@456.com"), Env("YUNJIAN_TEST_PASSWD", "745230")},
	    {Env("YUNJIAN_TEST_PEER_EMAIL", "123@123.com"), Env("YUNJIAN_TEST_PEER_PASSWD", "745230")},
	    Env("YUNJIAN_TEST_CLOSE_DISPOSABLE_USER", "0") == "1",
	};
}

Json::Value Object(std::initializer_list<std::pair<const char*, Json::Value>> fields)
{
	Json::Value object(Json::objectValue); //把测试字段聚合为 JSON 对象，随后用正常协议发送。
	for (const auto& [key, value] : fields)
		object[key] = value;
	return object;
}

std::string RunId()
{
	//为本轮测试生成标识，避免不同运行使用同一文件名或群名称。
	std::random_device random;
	std::uniform_int_distribution<unsigned int> hex(0, 15);
	std::string id(32, '0');
	for (auto& digit : id)
		digit = "0123456789abcdef"[hex(random)];
	return id;
}

Json::Value GateRequest(const Endpoint& gate, std::string_view path, const Json::Value& body)
{
	asio::io_context context; //用测试指定的网关建立 HTTP 请求，按 JSON 读取结果。
	tcp::socket socket(context);
	Connect(socket, gate);
	http::request<http::string_body> request(http::verb::post, std::string(path), 11);
	request.set(http::field::host, gate.host + ":" + gate.port);
	request.set(http::field::content_type, "application/json");
	request.keep_alive(false);
	request.body() = JsonToCompact(body);
	request.prepare_payload();
	http::write(socket, request);

	boost::beast::flat_buffer buffer;
	http::response<http::string_body> response;
	http::read(socket, buffer, response);
	if (response.result() != http::status::ok)
		throw std::runtime_error("Gate returned HTTP " + std::to_string(response.result_int()));

	return Decode(response.body());
}

Account Login(const Endpoint& gate, const Credentials& credentials)
{
	//从 HTTP 登录响应取到聊天地址和会话令牌。
	const auto data = GateRequest(gate, "/user_login",
	    Object({{"email", credentials.email}, {"passwd", credentials.password}}));
	ExpectError(data, 0);
	Account account{
	    data["uid"].asInt(),
	    data["token"].asString(),
	    {data["host"].asString(), data["port"].asString()},
	    {data["res_host"].asString(), data["res_port"].asString()},
	};
	if (account.uid <= 0 || account.token.empty() || account.chat.host.empty() ||
	    account.chat.port.empty())
		throw std::runtime_error("Gate login response is missing account or chat address");
	return account;
}

FramedConnection::FramedConnection(const Endpoint& endpoint, Channel channel) : channel(channel)
{
	Connect(socket, endpoint);
}

void FramedConnection::Send(std::uint16_t id, std::string_view body)
{
	//把消息号、长度和 JSON 按正式帧格式编码，再写出完整缓冲。
	const bool resource = channel == Channel::resource;
	std::array<unsigned char, 6> header{};
	endian::store_big_u16(header.data(), id);
	if (resource) {
		endian::store_big_u32(header.data() + 2, static_cast<std::uint32_t>(body.size()));
	} else {
		if (body.size() > UINT16_MAX)
			throw std::runtime_error("Chat request exceeds the frame size");
		endian::store_big_u16(header.data() + 2, static_cast<std::uint16_t>(body.size()));
	}
	const std::array buffers{asio::const_buffer(header.data(), resource ? 6 : 4),
	    asio::const_buffer(body.data(), body.size())};
	asio::write(socket, buffers);
}

std::string FramedConnection::Receive(std::uint16_t expected)
{
	std::cout << "Waiting for frame " << expected << std::endl;
	const bool resource = channel == Channel::resource;
	for (int skipped = 0; skipped < 100; ++skipped) {
		std::array<unsigned char, 6> header{};
		asio::read(socket, asio::buffer(header.data(), resource ? 6 : 4));
		const auto length = resource ? endian::load_big_u32(header.data() + 2)
		                             : endian::load_big_u16(header.data() + 2);
		if (length > 128 * 1024)
			throw std::runtime_error("Response frame exceeds 128 KiB");
		std::string body(length, '\0');
		asio::read(socket, asio::buffer(body));
		if (endian::load_big_u16(header.data()) == expected)
			return body;
	}
	throw std::runtime_error("Expected frame " + std::to_string(expected) + " did not arrive");
}

ChatClient::ChatClient(const Account& account)
    : connection(account.chat, Channel::chat), uid(account.uid)
{
	const auto login = Request(ID_CHAT_LOGIN, Object({{"uid", uid}, {"token", account.token}}));
	if (!login["threads_ok"].asBool())
		throw std::runtime_error("Chat login returned without a usable thread snapshot");
}

Json::Value ChatClient::Request(std::uint16_t id, const Json::Value& body, int expected_error)
{
	connection.Send(id, JsonToCompact(body));
	auto response = Wait(ResponseId(id));
	ExpectError(response, expected_error, id);
	return response;
}

Json::Value ChatClient::Wait(std::uint16_t id)
{
	return Decode(connection.Receive(id)); //等待指定的推送，其他先到的帧按类型留给后续断言。
}

ResourceClient::ResourceClient(const Account& account)
    : connection(account.resource, Channel::resource), uid(account.uid), token(account.token)
{
}

ResourceReply ResourceClient::Request(
    std::uint16_t id, Json::Value header, std::string_view payload, int expected_error)
{
	header["uid"] = uid;
	header["token"] = token;
	connection.Send(id, resource_frame::BuildFrame(header, payload.data(), payload.size()));

	const auto body = connection.Receive(ResponseId(id));
	ResourceReply response;
	const char* bytes = nullptr;
	std::size_t size = 0;
	if (!resource_frame::SplitFrame(body, response.header, bytes, size))
		throw std::runtime_error("Invalid resource response for request " + std::to_string(id));
	ExpectError(response.header, expected_error, id);
	response.payload.assign(bytes, size);
	return response;
}

void EnsureFriends(ChatClient& user, ChatClient& peer)
{
	if (user.Uid() == peer.Uid())
		throw std::runtime_error("Integration tests require two distinct accounts");

	const auto profile =
	    user.Request(ID_SEARCH_USER_REQ, Object({{"uid", std::to_string(peer.Uid())}}));
	if (profile["relation"].asInt() != 1) {
		user.Request(ID_ADD_FRIEND_REQ, Object({{"uid", user.Uid()}, {"touid", peer.Uid()},
		                                    {"applyname", "CTest"}, {"bakname", ""}}));
		peer.Request(ID_AUTH_FRIEND_REQ,
		    Object({{"fromuid", peer.Uid()}, {"touid", user.Uid()}, {"back", ""}}));
	}
}

Json::Value CreateGroup(ChatClient& owner, int member, const std::string& name)
{
	Json::Value members(Json::arrayValue);
	members.append(member); //追加到群成员列表。
	return owner.Request(ID_CREATE_GROUP_REQ, Object({
	                                              {"fromuid", owner.Uid()},
	                                              {"name", name},
	                                              {"members", members},
	                                          }));
}

Json::Value ChatHistory(ChatClient& user, Json::Int64 thread, Json::Int64 after, bool changes)
{
	//使用真实的历史分页接口，并指定是否拉取变更流。
	return user.Request(ID_LOAD_CHAT_MSG_REQ, Object({
	                                              {"fromuid", user.Uid()},
	                                              {"thread_id", thread},
	                                              {"message_id", after},
	                                              {"changes", changes},
	                                          }));
}

void GroupAction(ChatClient& user, Json::Int64 group, const std::string& action, int error)
{
	//给群操作请求带上会话和动作，并用预期错误码判断结果。
	user.Request(ID_GROUP_MEMBER_OP_REQ,
	    Object({
	        {"fromuid", user.Uid()},
	        {"thread_id", group},
	        {"action", action},
	    }),
	    error);
}

Json::Value CreateFileMessage(ChatClient& sender, ChatClient& reader, const std::string& name,
    const std::string& digest, std::size_t bytes, Json::Int64 group)
{
	const auto thread =
	    group > 0 ? group
	              : sender
	                    .Request(ID_CREATE_PRIVATE_CHAT_REQ, Object({
	                                                             {"fromuid", sender.Uid()},
	                                                             {"touid", reader.Uid()},
	                                                         }))["thread_id"]
	                    .asInt64();
	const int receiver = group > 0 ? 0 : reader.Uid();
	const auto id = RunId();
	const auto reply =
	    sender.Request(ID_RESOURCE_CHAT_MSG_REQ, Object({
	                                                 {"fromuid", sender.Uid()},
	                                                 {"touid", receiver},
	                                                 {"thread_id", thread},
	                                                 {"thread_type", group > 0 ? 2 : 1},
	                                                 {"md5", digest},
	                                                 {"name", name},
	                                                 {"unique_id", id},
	                                                 {"token", "chat-session"},
	                                                 {"msg_type", 3},
	                                                 {"file_name", name},
	                                                 {"file_size", Json::UInt64(bytes)},
	                                             }));
	return Object({{"message_id", reply["message_id"]}, {"thread_id", thread}, {"touid", receiver},
	    {"thread_type", group > 0 ? 2 : 1}, {"unique_id", id}});
}

void RecallMessage(ChatClient& sender, Json::Int64 message)
{
	//走聊天协议提交撤回，测试仍需观察历史或通知中的变化。
	sender.Request(ID_RECALL_MSG_REQ, Object({{"message_id", message}}));
}

} // namespace integration
