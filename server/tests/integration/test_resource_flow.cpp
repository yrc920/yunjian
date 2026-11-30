#include "TestClient.h"
#include "TestSupport.h"
#include "protocol/const.h"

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

Json::Value DownloadHeader(int uid, const std::string& name, int seq)
{
    return Object({{"owner_uid", uid}, {"name", name}, {"seq", seq}});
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
                   std::string_view expected)
{
    for (std::size_t offset = 0; offset < expected.size(); offset += chunkSize) {
        const int sequence = static_cast<int>(offset / chunkSize + 1);
        const auto reply = client.Request(ID_DOWN_LOAD_FILE_REQ, DownloadHeader(owner, name, sequence));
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

    StoredFiles files(name);
    files.Track(first.uid);
    files.Track(second.uid);
    {
        ResourceClient left(first);
        ResourceClient right(second);
        left.Request(ID_UPLOAD_FILE_REQ, UploadHeader(key, name, bytes.size(), 0, chunkSize),
                     payload.substr(0, chunkSize));
        right.Request(ID_UPLOAD_FILE_REQ, UploadHeader(key, name, bytes.size(), 0, chunkSize),
                      payload.substr(0, chunkSize));
        left.Request(ID_UPLOAD_FILE_REQ, UploadHeader(key, name, bytes.size(), chunkSize, chunkSize),
                     payload.substr(chunkSize, chunkSize));
    }

    // 新连接先读取服务端已落盘位置，再继续原文件。
    ResourceClient left(first);
    ResourceClient right(second);
    auto resume = [&](ResourceClient& client, std::size_t offset) {
        const auto state = client.Request(ID_SYNC_FILE_REQ, Object({{"md5", key}}));
        CHECK_EQ(state.header["name"].asString(), name);
        CHECK_EQ(state.header["trans_size"].asUInt64(), offset);
        for (; offset < bytes.size(); offset += chunkSize) {
            const auto chunk = payload.substr(offset, chunkSize);
            client.Request(ID_UPLOAD_FILE_REQ, UploadHeader(key, name, bytes.size(), offset, chunk.size()),
                           chunk);
        }
    };
    resume(left, chunkSize * 2);
    resume(right, chunkSize);
    CheckDownload(left, first.uid, name, payload);
    CheckDownload(right, second.uid, name, payload);
    Account expired = first;
    expired.token = "expired-ctest-token";
    ResourceClient invalid(expired);
    invalid.Request(ID_DOWN_LOAD_FILE_REQ, DownloadHeader(first.uid, name, 1), {},
                    ErrorCodes::TokenInvalid);
    left.Request(ID_DOWN_LOAD_FILE_REQ, DownloadHeader(first.uid, name, 4), {},
                 ResourceError::FileOffsetInvalid);
}

} // namespace

int main()
{
    return test::Run({{"resource transfer, independent resume and token check", ResourceFlow}});
}
