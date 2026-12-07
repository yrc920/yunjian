#include "transfer/ResourceHandler.h"

#include "cache/CacheKeys.h"
#include "cache/RedisMgr.h"
#include "config/ConfigMgr.h"
#include "logging/Log.h"
#include "protocol/Protocol.h"
#include "protocol/ResourceFrame.h"
#include "storage/FileSystem.h"
#include "storage/MysqlDao.h"
#include "transfer/LogicSystem.h"
#include "storage/StoragePath.h"

#include <array>
#include <boost/filesystem.hpp>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <json/json.h>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

//上传与下载在这里检查身份、文件名、偏移和消息权限，校验完成后才允许访问磁盘。

namespace {
constexpr int kDefaultQuotaMb = 1024;

using namespace resource_frame; //帧编码与文件名约束在 ResourceFrame.h，可被单元测试直接调用

//资源通道的请求与回包共用同一种包体：4 字节头长 + JSON 头 + 数据段。
//上传与下载带分片，续传同步只是数据段为空；两端各只有一套拆帧逻辑
void SendResponse(
    const std::shared_ptr<CSession>& session, const Json::Value& header, std::uint16_t msg_id)
{
	session->Send(BuildFrame(header, nullptr, 0), msg_id); //把资源操作结果按响应编号排到当前连接。
}

//返回ErrorCodes，用来区分“uid没有登录令牌”和“令牌不匹配”
int ValidateToken(int uid, const std::string& token)
{
	if (uid <= 0 || token.empty())
		return ErrorCodes::UidInvalid; //用户或会话身份无效。

	std::string value;
	if (!RedisMgr::GetInstance()->Get(UserTokenKey(uid), value))
		return ErrorCodes::UidInvalid; //Redis里没有这个uid的令牌，token无从比对
	if (value != token)
		return ErrorCodes::TokenInvalid;
	return RedisMgr::GetInstance()->Get(AccountSuspensionKey(uid), value)
	           ? ErrorCodes::AccountSuspended : ErrorCodes::Success;
}

//首个请求校验token并把uid绑到连接，后续分片也检查令牌撤销
int EnsureSessionUser(const std::shared_ptr<CSession>& session, int uid, const std::string& token)
{
	if (uid <= 0)
		return ErrorCodes::UidInvalid; //用户或会话身份无效。

	const int bound_uid = session->GetUserId();
	//先校验这条记录属于目标账号，再修改持久化状态。
	if (bound_uid != 0 && bound_uid != uid)
		return ErrorCodes::TokenInvalid; //登录凭据失效。

	const int error = ValidateToken(uid, token);
	//请求没有通过这一轮校验，下面按该错误返回。
	if (error != ErrorCodes::Success)
		return error;
	return session->BindUser(uid) ? ErrorCodes::Success : ErrorCodes::TokenInvalid;
}

//用户已用存储：统计该用户目录下的所有文件（含上传中的 .part）。
//只在首片调用一次，文件数上千时也只是一次目录遍历
long long StorageUsage(int uid)
{
	boost::system::error_code ec;
	auto dir = ConfigMgr::Inst().GetStoragePath() / std::to_string(uid);
	//先检查实际文件是否还在磁盘上。
	if (!boost::filesystem::exists(dir, ec))
		return 0;

	long long total = 0;
	boost::filesystem::recursive_directory_iterator it(dir, ec), end;
	while (it != end && !ec) {
		//只把普通文件当成可以处理的附件。
		if (boost::filesystem::is_regular_file(it->path(), ec))
			//从文件系统获取实际大小。
			total += static_cast<long long>(boost::filesystem::file_size(it->path(), ec));
		it.increment(ec);
	}
	return total;
}

//上传前检查配额：0 表示不限制；配置缺失时用默认值
bool CheckQuota(int uid, const std::string& name, const std::string& key, long long incoming)
{
	const std::string configured = ConfigMgr::Inst().GetValue("Storage", "QuotaMB");
	const long long quota_mb =
	    configured.empty() ? kDefaultQuotaMb : std::atoll(configured.c_str());
	if (quota_mb <= 0)
		return true;

	const long long limit = quota_mb * 1024 * 1024;
	const long long reserved = LogicSystem::GetInstance()->ReservedUploadBytes(uid, key);
	long long used = StorageUsage(uid);

	//同名文件会被覆盖，重传前先把它已占的空间扣掉，否则重发同一张大图会被配额挡住
	boost::system::error_code ec;
	auto dir = ConfigMgr::Inst().GetStoragePath() / std::to_string(uid);
	for (const std::string& candidate : {name, name + "." + key + kUploadPartSuffix}) {
		const auto path = dir / candidate;
		//只把普通文件当成可以处理的附件。
		if (boost::filesystem::is_regular_file(path, ec))
			//从文件系统获取实际大小。
			used -= static_cast<long long>(boost::filesystem::file_size(path, ec));
	}
	if (used < 0)
		used = 0;
	used += reserved;

	if (used + incoming <= limit)
		return true;

	Log::Warn() << "[resource] quota exceeded uid=" << uid << " used=" << used
	            << " incoming=" << incoming << " limit=" << limit;
	return false;
}

void SendUploadResponse(const std::shared_ptr<CSession>& session, bool avatar, int error,
    const std::string& md5, const std::string& name, int seq, long long total_size,
    long long trans_size, int last, int uid)
{
	Json::Value rtvalue;
	rtvalue["error"] = error;
	rtvalue["md5"] = md5;
	rtvalue["name"] = name;
	rtvalue["seq"] = seq;
	rtvalue["total_size"] = Json::Int64(total_size);
	rtvalue["trans_size"] = Json::Int64(trans_size);
	rtvalue["last"] = last;
	rtvalue["uid"] = uid;

	SendResponse(session, rtvalue, avatar ? ID_UPLOAD_HEAD_ICON_RSP : ID_UPLOAD_FILE_RSP);
}

}

void resource::HandleUpload(std::shared_ptr<CSession> session, const std::string& data, bool avatar)
{
	Json::Value root;
	const char* payload = nullptr;
	std::size_t payload_len = 0;
	if (!SplitFrame(data, root, payload, payload_len)) { //帧头不合法
		SendUploadResponse(session, avatar, ErrorCodes::Error_Json, "", "", 0, 0, 0, 0, 0);
		return;
	}

	//类型必须逐项检查：JsonCpp的asInt()会把字符串转成0，不能先取值再判断
	if (!root["md5"].isString() || !root["name"].isString() || !root["seq"].isInt() ||
	    !root["trans_size"].isInt64() || !root["total_size"].isInt64() || !root["last"].isInt() ||
	    !root["uid"].isInt() || !root["token"].isString()) {
		SendUploadResponse(session, avatar, ErrorCodes::Error_Json, "", "", 0, 0, 0, 0, 0);
		return;
	}

	//聊天图片额外带消息信息；头像与普通文件不带，缺省为0
	if ((root.isMember("message_id") && !root["message_id"].isInt64()) ||
	    (root.isMember("touid") && !root["touid"].isInt()) ||
	    (root.isMember("thread_id") && !root["thread_id"].isInt64()) ||
	    (root.isMember("unique_id") && !root["unique_id"].isString()) ||
	    (root.isMember("thread_type") && !root["thread_type"].isInt())) {
		SendUploadResponse(session, avatar, ErrorCodes::Error_Json, "", "", 0, 0, 0, 0, 0);
		return;
	}
	const long long chat_msg_id = root.get("message_id", Json::Int64(0)).asInt64(); //读取消息标识。
	const int touid = root.get("touid", 0).asInt();
	const long long chat_thread_id = root.get("thread_id", Json::Int64(0)).asInt64(); //读取会话标识。
	const std::string unique_id = root.get("unique_id", "").asString();
	//群聊资源上传带 2，资源服务器据此把完成通知发到发送者所在实例再广播
	const int thread_type = root.get("thread_type", 1).asInt() == 2 ? 2 : 1;

	const std::string md5 = root["md5"].asString(); //资源内容ID，也是续传键
	const std::string digest = root["digest"].isString() ? root["digest"].asString() : md5;
	const std::string name = root["name"].asString(); //落盘文件名
	const std::string token = root["token"].asString(); //首片校验用
	const int uid = root["uid"].asInt(); //上传者
	const int seq = root["seq"].asInt(); //分片序号，从1开始
	const long long total_size = root["total_size"].asInt64(); //文件总大小
	const long long trans_size = root["trans_size"].asInt64(); //本片结束后的偏移
	const int last = root["last"].asInt(); //是否最后一片

	if (!IsMd5(md5) || !IsMd5(digest) || !IsSafeName(name)) {
		SendUploadResponse(session, avatar, ResourceError::FileNameInvalid, md5, name, seq,
		    total_size, trans_size, last, uid);
		return;
	}

	static const auto maxFileBytes = [] {
		const auto value = ConfigMgr::Inst().GetValue("Storage", "MaxFileMiB");
		const auto mib = std::atoll(value.c_str());
		return (mib > 0 && mib <= 4096 ? mib : 100LL) * 1024 * 1024;
	}();
	if (total_size <= 0 || total_size > maxFileBytes) {
		SendUploadResponse(session, avatar, ResourceError::FileTooLarge, md5, name, seq, total_size,
		    trans_size, last, uid);
		return;
	}

	//trans_size必须与seq对应的偏移一致；last只能出现在最后一片
	if (seq < 1 || trans_size <= 0 || trans_size > total_size || payload_len == 0 ||
	    payload_len > wire::fileChunkBytes || (last != 1 && payload_len != wire::fileChunkBytes) ||
	    (last == 1) != (trans_size == total_size)) {
		SendUploadResponse(session, avatar, ResourceError::FileDataInvalid, md5, name, seq,
		    total_size, trans_size, last, uid);
		return;
	}

	const int auth_error = EnsureSessionUser(session, uid, token); //首片校验token，后续校验连接绑定
	if (auth_error != ErrorCodes::Success) {
		SendUploadResponse(
		    session, avatar, auth_error, md5, name, seq, total_size, trans_size, last, uid);
		return;
	}

	//头像与通用文件都按用户分目录：下载时拿 owner_uid 就能拼出同一路径。
	//上传期间先写 .part，最后一片落盘后由文件线程改名，中断的上传不会变成正式资源
	auto storage = ConfigMgr::Inst().GetStoragePath();
	boost::filesystem::path file_path =
	    storage / std::to_string(uid) / (name + "." + md5 + kUploadPartSuffix);

	//第一片建立进度记录：路径、总大小、是否头像都在此时固定下来
	std::shared_ptr<FileInfo> file_info;
	std::unique_lock<std::mutex> progress_lock;
	if (seq == 1) {
		static std::array<std::mutex, 64> quota_locks;
		std::lock_guard<std::mutex> quota_lock(
		    quota_locks[static_cast<unsigned int>(uid) % quota_locks.size()]);
		if (!CheckQuota(uid, name, md5, total_size)) {
			SendUploadResponse(session, avatar, ResourceError::FileQuotaExceeded, md5, name, seq,
			    total_size, trans_size, last, uid);
			return;
		}
		auto previous = LogicSystem::GetInstance()->GetFileInfo(uid, md5);
		std::unique_lock<std::mutex> previous_lock;
		if (previous)
			previous_lock = std::unique_lock(previous->_mutex);
		file_info = std::make_shared<FileInfo>();
		file_info->_md5 = md5; //续传键
		file_info->_digest = digest;
		file_info->_message_id = chat_msg_id;
		file_info->_remaining.store(total_size);
		file_info->_name = name; //落盘文件名
		file_info->_file_path = file_path.string(); //绝对或相对存储路径
		file_info->_uid = uid; //归属用户
		file_info->_total_size = total_size; //总大小
		file_info->_avatar = avatar; //最后一片是否写user.icon
		file_info->_accepted_seq = 1; //首片已被逻辑线程接收
		progress_lock = std::unique_lock(file_info->_mutex);
		LogicSystem::GetInstance()->AddFileInfo(file_info); //登记到内存进度表
	} else {
		//内存没有就查Redis；换连接续传依赖这份记录
		if (!LogicSystem::GetInstance()->LoadFileInfo(uid, md5, file_info)) {
			SendUploadResponse(session, avatar, ResourceError::FileNotExists, md5, name, seq,
			    total_size, trans_size, last, uid);
			return;
		}

		progress_lock = std::unique_lock(file_info->_mutex);
		if (LogicSystem::GetInstance()->GetFileInfo(uid, md5) != file_info) {
			SendUploadResponse(session, avatar, ResourceError::FileSeqInvalid, md5, name, seq,
			    total_size, trans_size, last, uid);
			return;
		}
		//续传必须沿用第一次请求确定的路径与总大小，防止同名请求覆盖别的文件
		if (file_info->_name != name || file_info->_uid != uid ||
		    file_info->_total_size != total_size || file_info->_avatar != avatar ||
		    file_info->_message_id != chat_msg_id || file_info->_digest != digest) {
			SendUploadResponse(session, avatar, ResourceError::FileDataInvalid, md5, name, seq,
			    total_size, trans_size, last, uid);
			return;
		}

		//通用资源走拥塞窗口，多个分片可能在途；按“已接收序号”而不是落盘序号判断，
		//落盘由同一文件的文件线程按队列顺序完成，不会写出空洞
		if (seq != file_info->_accepted_seq + 1) {
			SendUploadResponse(session, avatar, ResourceError::FileSeqInvalid, md5, name, seq,
			    total_size, trans_size, last, uid);
			return;
		}
		file_info->_accepted_seq = seq; //后续分片可以继续进入窗口
	}

	//写盘是异步的：文件线程只回结果，这里补齐请求上下文字段再回包
	auto callback = [session, avatar, md5, name, seq, total_size, trans_size, last, uid](
	                    const Json::Value& result) {
		Json::Value response = result; //error 与文件线程产出的字段
		response["md5"] = md5;
		response["name"] = name;
		response["seq"] = seq;
		response["total_size"] = Json::Int64(total_size);
		response["trans_size"] = Json::Int64(trans_size);
		response["last"] = last;
		response["uid"] = uid;
		SendResponse(session, response, avatar ? ID_UPLOAD_HEAD_ICON_RSP : ID_UPLOAD_FILE_RSP);
	};

	auto task =
	    std::make_shared<FileTask>(session, uid, file_path.string(), name, md5, seq, total_size,
	        trans_size, last, std::string(payload, payload_len), avatar, std::move(callback));
	task->_progress = file_info;
	task->_digest = digest;
	task->_chat_msg_id = chat_msg_id;
	task->_touid = touid;
	task->_thread_id = chat_thread_id;
	task->_thread_type = thread_type;
	task->_unique_id = unique_id;
	if (!FileSystem::GetInstance()->PostUploadTask(std::move(task))) {
		file_info->_accepted_seq = seq - 1;
		if (seq == 1)
			LogicSystem::GetInstance()->RemoveFileInfo(file_info); //清掉已经完成或取消的续传记录。
		SendUploadResponse(session, avatar, ErrorCodes::ServiceUnavailable, md5, name, seq,
		    total_size, trans_size, last, uid);
	}
}

//只返回服务器已确认的一段连续进度，客户端以这个位置继续发片。
void resource::HandleSync(std::shared_ptr<CSession> session, const std::string& data)
{
	Json::Value root;
	Json::Value rtvalue;
	rtvalue["error"] = ErrorCodes::Error_Json;

	//请求与回包同一种包体：续传同步没有数据段，多带字节说明客户端拼错了
	const char* payload = nullptr;
	std::size_t payload_len = 0;
	if (!SplitFrame(data, root, payload, payload_len) || payload_len != 0 ||
	    !root["md5"].isString() || !root["uid"].isInt() || !root["token"].isString()) {
		SendResponse(session, rtvalue, ID_SYNC_FILE_RSP); //字段不全直接回错误
		return;
	}

	const std::string md5 = root["md5"].asString(); //要查的传输
	const int uid = root["uid"].asInt(); //请求者
	const std::string token = root["token"].asString(); //重新校验身份

	if (!IsMd5(md5)) {
		rtvalue["error"] = ResourceError::FileDataInvalid; //续传键格式不对
		SendResponse(session, rtvalue, ID_SYNC_FILE_RSP);
		return;
	}

	const int auth_error = EnsureSessionUser(session, uid, token);
	if (auth_error != ErrorCodes::Success) {
		rtvalue["error"] = auth_error; //uid没有令牌或与连接身份不符
		SendResponse(session, rtvalue, ID_SYNC_FILE_RSP);
		return;
	}

	std::shared_ptr<FileInfo> file_info;
	if (!LogicSystem::GetInstance()->LoadFileInfo(uid, md5, file_info)) { //内存/Redis都没有
		rtvalue["error"] = ResourceError::FileNotExists;
		rtvalue["md5"] = md5;
		SendResponse(session, rtvalue, ID_SYNC_FILE_RSP);
		return;
	}

	std::lock_guard<std::mutex> progress_lock(file_info->_mutex);
	rtvalue["error"] = ErrorCodes::Success; //把已落盘位置告诉客户端
	rtvalue["md5"] = md5;
	rtvalue["name"] = file_info->_name;
	rtvalue["seq"] = file_info->_seq; //最后落盘分片
	rtvalue["trans_size"] = Json::Int64(file_info->_trans_size); //已落盘字节数
	rtvalue["total_size"] = Json::Int64(file_info->_total_size); //总大小
	SendResponse(session, rtvalue, ID_SYNC_FILE_RSP);
}

namespace {

//下载回包统一走二进制帧：错误也只有 JSON 头、没有分片。
//name 与 seq 能确定时一并回传，客户端据此找回本次下载并显示对应错误
void SendDownloadError(const std::shared_ptr<CSession>& session, int error,
    const std::string& name = {}, int seq = 0, const std::string& key = {})
{
	Json::Value header;
	header["error"] = error;
	if (!name.empty())
		header["name"] = name;
	if (seq > 0)
		header["seq"] = seq;
	if (!key.empty())
		header["download_key"] = key;
	session->Send(BuildFrame(header, nullptr, 0), ID_DOWN_LOAD_FILE_RSP);
}

} // namespace

//先核对当前连接的身份和资源是否可访问，再创建读盘任务。
void resource::HandleDownload(std::shared_ptr<CSession> session, const std::string& data)
{
	Json::Value root;
	const char* payload = nullptr; //下载请求同样带头长，数据段必须为空
	std::size_t payload_len = 0;
	if (!SplitFrame(data, root, payload, payload_len) || payload_len != 0 || !root["uid"].isInt() ||
	    !root["token"].isString() || !root["owner_uid"].isInt() || !root["name"].isString() ||
	    !root["seq"].isInt() || (root.isMember("message_id") && !root["message_id"].isInt64()) ||
	    (root.isMember("download_key") && !root["download_key"].isString())) {
		SendDownloadError(session, ErrorCodes::Error_Json); //字段不全，连名字都没有
		return;
	}

	const int uid = root["uid"].asInt(); //请求者，用于token校验
	const std::string token = root["token"].asString();
	const int owner_uid = root["owner_uid"].asInt(); //文件属于谁
	const std::string name = root["name"].asString(); //资源文件名
	const int seq = root["seq"].asInt();
	const auto key = root.get("download_key", "").asString();
	const auto message_id = root.get("message_id", Json::Int64(0)).asInt64(); //读取服务端消息号。
	if (key.size() > 160) {
		SendDownloadError(session, ErrorCodes::Error_Json, name, seq);
		return;
	}

	if (!IsSafeName(name) || owner_uid <= 0 || seq < 1) {
		SendDownloadError(
		    session, ResourceError::FileNameInvalid, name, seq, key); //文件名/归属/序号非法
		return;
	}

	const int auth_error = EnsureSessionUser(session, uid, token);
	if (auth_error != ErrorCodes::Success) {
		SendDownloadError(session, auth_error, name, seq, key); //未认证、uid无效或换了uid
		return;
	}

	//逐片检查当前成员资格与消息状态，退群或撤回后即停止继续下载。
	if (!MysqlDao::GetInstance()->CanAccessResource(uid, owner_uid, name, message_id)) {
		Log::Warn() << "[resource] download denied requester=" << uid << " owner=" << owner_uid
		            << " name=" << name;
		//对外与"文件不存在"一致，不向非成员暴露该文件是否存在
		SendDownloadError(session, ResourceError::FileNotExists, name, seq, key);
		return;
	}

	//上传与下载统一按归属用户分目录，owner_uid就是上传时的uid
	auto path = ConfigMgr::Inst().GetStoragePath() / std::to_string(owner_uid) / name;
	auto callback = [session, name, seq, key](
	                    const Json::Value& result, const std::string& payload) {
		//错误时只有error，成功时带 is_last / current_size / total_size 与原始分片
		Json::Value response = result;
		response["name"] = name; //客户端按资源名找回本次下载
		response["seq"] = seq;
		if (!key.empty())
			response["download_key"] = key;
		session->Send(BuildFrame(response, payload.data(), payload.size()), ID_DOWN_LOAD_FILE_RSP);
	};

	auto task =
	    std::make_shared<DownloadTask>(session, path.string(), name, seq, std::move(callback));
	boost::system::error_code size_error;
	const auto bytes = boost::filesystem::file_size(path, size_error); //从文件系统获取实际大小。
	task->_small = !size_error && bytes <= 2 * wire::fileChunkBytes;
	if (!FileSystem::GetInstance()->PostDownloadTask(std::move(task)))
		SendDownloadError(session, ErrorCodes::ServiceUnavailable, name, seq, key);
}
