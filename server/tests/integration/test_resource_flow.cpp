#include "TestClient.h"
#include "TestSupport.h"
#include "protocol/const.h"
#include "util/Defer.h"

#include <cstdlib>
#include <filesystem>
#include <vector>

using namespace integration;

namespace {

constexpr std::size_t chunkSize = MAX_FILE_LEN;

Json::Value UploadHeader(const std::string& key, const std::string& name, std::size_t total,
                         std::size_t offset, std::size_t size)
{
    return Object({
        {"md5", key}, {"name", name}, {"seq", static_cast<int>(offset / chunkSize + 1)},
        {"total_size", Json::UInt64(total)}, {"trans_size", Json::UInt64(offset + size)},
        {"last", offset + size == total ? 1 : 0},
    });
}

Json::Value DownloadHeader(int uid, const std::string& name, int seq, Json::Int64 message_id)
{
    return Object({{"owner_uid", uid}, {"name", name}, {"seq", seq}, {"message_id", message_id}});
}

class StoredFiles {
public:
    explicit StoredFiles(const std::string& name) : name(name) {}

    void Track(int uid)
    {
        if (const char* root = std::getenv("YUNJIAN_TEST_STORAGE"); root && *root)
            paths.push_back(std::filesystem::path(root) / std::to_string(uid) / name);
    }

    ~StoredFiles()
    {
        for (const auto& file : paths) {
            std::error_code error;
            std::filesystem::remove(file, error);
            auto partial = file;
            partial += UPLOAD_PART_SUFFIX;
            std::filesystem::remove(partial, error);
        }
    }

private:
    std::string name;
    std::vector<std::filesystem::path> paths;
};

void CheckDownload(ResourceClient& client, int owner, const std::string& name,
                   std::string_view expected, Json::Int64 message_id)
{
    for (std::size_t offset = 0; offset < expected.size(); offset += chunkSize) {
        const int sequence = static_cast<int>(offset / chunkSize + 1);
        const auto reply = client.Request(ID_DOWN_LOAD_FILE_REQ, DownloadHeader(owner, name, sequence, message_id));
        const auto chunk = expected.substr(offset, chunkSize);
        CHECK(reply.payload == chunk);
        CHECK_EQ(reply.header["seq"].asInt(), sequence);
        CHECK_EQ(reply.header["is_last"].asBool(), offset + chunk.size() == expected.size());
    }
}

void ResourceFlow()
{
    const auto settings = Settings::Read();
    const auto first = Login(settings.gate, settings.user);
    const auto second = Login(settings.gate, settings.peer);
    CHECK(first.uid != second.uid);

    const auto key = RunId();
    const auto name = "ctest-" + key + ".bin";
    // 两个账号同时上传同名同内容的文件，各自的续传位置独立。
    std::string bytes(chunkSize * 2 + 1, '\0');
    for (std::size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = static_cast<char>((i * 31 + i / chunkSize * 113) % 256);
    const std::string_view payload(bytes);
    const std::string digest = "275f5cecc1f57584c41fc6f5f2034a88";

    ChatClient sender(first);
    ChatClient reader(second);
    EnsureFriends(sender, reader);
    const auto firstMessage = CreateFileMessage(sender, reader, name, key, bytes.size());
    const auto secondMessage = CreateFileMessage(reader, sender, name, key, bytes.size());
    const auto firstId = firstMessage["message_id"].asInt64();
    const auto secondId = secondMessage["message_id"].asInt64();
    CHECK(firstId > 0 && secondId > 0);
    const auto thread = firstMessage["thread_id"].asInt64();
    const auto pending = ChatHistory(reader, thread, firstId - 1)["text_array"];
    CHECK(!pending.empty());
    CHECK_EQ(pending[0]["message_id"].asInt64(), firstId);
    CHECK(pending[0]["resource_ready"].isBool());
    CHECK(!pending[0]["resource_ready"].asBool());
    auto header = [&](const Json::Value& message, std::size_t offset, std::size_t size) {
        auto result = UploadHeader(key, name, bytes.size(), offset, size);
        result["digest"] = digest;
        for (const auto& field : message.getMemberNames())
            result[field] = message[field];
        return result;
    };

    const auto group = CreateGroup(sender, reader.Uid(), "ctest-resource-" + key.substr(0, 8))["thread_id"].asInt64();
    Defer dismiss([&] {
        try {
            GroupAction(sender, group, "dismiss");
        } catch (const std::exception& error) {
            std::cerr << "Could not dismiss test group " << group << ": " << error.what() << '\n';
        }
    });
    auto groupMessage = CreateFileMessage(sender, reader, name, key, bytes.size(), group);
    groupMessage["md5"] = RunId();

    StoredFiles files(name);
    files.Track(first.uid);
    files.Track(second.uid);
    {
        ResourceClient left(first);
        ResourceClient right(second);
        left.Request(ID_UPLOAD_FILE_REQ, header(firstMessage, 0, chunkSize),
                     payload.substr(0, chunkSize));
        left.Request(ID_UPLOAD_FILE_REQ, header(groupMessage, 0, chunkSize),
                     payload.substr(0, chunkSize));
        right.Request(ID_UPLOAD_FILE_REQ, header(secondMessage, 0, chunkSize),
                      payload.substr(0, chunkSize));
        left.Request(ID_UPLOAD_FILE_REQ, header(firstMessage, chunkSize, chunkSize),
                     payload.substr(chunkSize, chunkSize));
    }

    // 新连接先读取服务端已落盘位置，再继续原文件。
    ResourceClient left(first);
    ResourceClient right(second);
    auto resume = [&](ResourceClient& client, const Json::Value& message, std::size_t offset) {
        const auto state = client.Request(ID_SYNC_FILE_REQ, Object({{"md5", message.get("md5", key)}}));
        CHECK_EQ(state.header["name"].asString(), name);
        CHECK_EQ(state.header["trans_size"].asUInt64(), offset);
        for (; offset < bytes.size(); offset += chunkSize) {
            const auto chunk = payload.substr(offset, chunkSize);
            client.Request(ID_UPLOAD_FILE_REQ, header(message, offset, chunk.size()),
                           chunk);
        }
    };
    resume(left, firstMessage, chunkSize * 2);
    resume(right, secondMessage, chunkSize);
    auto different = UploadHeader(RunId(), name, 1, 0, 1);
    different["digest"] = "9dd4e461268c8034f5c8564e155c67a6"; //单字节 x
    left.Request(ID_UPLOAD_FILE_REQ, different, "x", ResourceError::FileDataInvalid);
    CheckDownload(left, first.uid, name, payload, firstId);
    CheckDownload(right, second.uid, name, payload, secondId);
    CheckDownload(right, first.uid, name, payload, firstId);
    RecallMessage(sender, firstId);
    right.Request(ID_DOWN_LOAD_FILE_REQ, DownloadHeader(first.uid, name, 1, firstId), {},
                  ResourceError::FileNotExists);
    Account expired = first;
    expired.token = "expired-ctest-token";
    ResourceClient invalid(expired);
    invalid.Request(ID_DOWN_LOAD_FILE_REQ, DownloadHeader(first.uid, name, 1, firstId), {},
                    ErrorCodes::TokenInvalid);
    left.Request(ID_DOWN_LOAD_FILE_REQ, DownloadHeader(second.uid, name, 4, secondId), {},
                 ResourceError::FileOffsetInvalid);

    resume(left, groupMessage, chunkSize);
    const auto reused = left.Request(ID_UPLOAD_FILE_REQ, header(groupMessage, 0, chunkSize),
                                     payload.substr(0, chunkSize));
    CHECK(reused.header["complete"].asBool());
    const auto groupId = groupMessage["message_id"].asInt64();
    CheckDownload(right, first.uid, name, payload, groupId);
    GroupAction(reader, group, "leave");
    right.Request(ID_DOWN_LOAD_FILE_REQ, DownloadHeader(first.uid, name, 1, groupId), {},
                  ResourceError::FileNotExists);
}

} // namespace

int main()
{
    return test::Run({{"resource transfer, independent resume and token check", ResourceFlow}});
}
