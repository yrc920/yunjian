#pragma once

#include <boost/asio.hpp>
#include <json/json.h>

#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>

namespace integration {

struct Endpoint {
    std::string host;
    std::string port;
};

struct Credentials {
    std::string email;
    std::string password;
};

struct Settings {
    Endpoint gate;
    Credentials user;
    Credentials peer;
    bool closeDisposableUser = false;

    static Settings Read();
};

struct Account {
    int uid = 0;
    std::string token;
    Endpoint chat;
    Endpoint resource;
};

Json::Value Object(std::initializer_list<std::pair<const char*, Json::Value>> fields);
std::string RunId();
Json::Value GateRequest(const Endpoint& gate, std::string_view path, const Json::Value& body);
Account Login(const Endpoint& gate, const Credentials& credentials);

enum class Channel { chat, resource };

class FramedConnection {
public:
    FramedConnection(const Endpoint& endpoint, Channel channel);
    void Send(std::uint16_t id, std::string_view body);
    std::string Receive(std::uint16_t expected);

private:
    boost::asio::io_context context;
    boost::asio::ip::tcp::socket socket{context};
    Channel channel;
};

class ChatClient {
public:
    explicit ChatClient(const Account& account);
    Json::Value Request(std::uint16_t id, const Json::Value& body, int expected_error = 0);
    Json::Value Wait(std::uint16_t id);
    int Uid() const { return uid; }

private:
    FramedConnection connection;
    int uid;
};

struct ResourceReply {
    Json::Value header;
    std::string payload;
};

class ResourceClient {
public:
    explicit ResourceClient(const Account& account);
    ResourceReply Request(std::uint16_t id, Json::Value header,
                          std::string_view payload = {}, int expected_error = 0);

private:
    FramedConnection connection;
    int uid;
    std::string token;
};

void EnsureFriends(ChatClient& user, ChatClient& peer);
Json::Value ChatHistory(ChatClient& user, Json::Int64 thread, Json::Int64 after, bool changes = false);
Json::Value CreateGroup(ChatClient& owner, int member, const std::string& name);
void GroupAction(ChatClient& user, Json::Int64 group, const std::string& action, int error = 0);
Json::Value CreateFileMessage(ChatClient& sender, ChatClient& reader, const std::string& name,
                              const std::string& digest, std::size_t bytes, Json::Int64 group = 0);
void RecallMessage(ChatClient& sender, Json::Int64 message);

} // namespace integration
