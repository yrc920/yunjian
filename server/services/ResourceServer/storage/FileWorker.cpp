#include "storage/FileWorker.h"

#include "cache/CacheKeys.h"
#include "cache/RedisMgr.h"
#include "logging/Log.h"
#include "protocol/JsonUtil.h"
#include "protocol/Protocol.h"
#include "rpc/ChatGrpcClient.h"
#include "storage/MysqlDao.h"
#include "storage/StoragePath.h"
#include "transfer/LogicSystem.h"

#include <array>
#include <boost/filesystem.hpp>
#include <chrono>
#include <ctime>
#include <exception>
#include <fstream>
#include <iostream>
#include <json/json.h>
#include <memory>
#include <mutex>
#include <openssl/evp.h>
#include <string>
#include <thread>
#include <utility>

//按预期偏移写分片，正式文件只有在收齐并验证后才出现。

namespace {

//文件线程只把结果放进Json，回包字段由逻辑层的回调补齐
void FinishTask(const std::shared_ptr<FileTask>& task, int error, bool complete = false)
{
	//写盘失败时把“已接收序号”退回落盘位置，客户端重传这一片不会因为窗口超前面被拒
	if (error != ErrorCodes::Success)
		task->_progress->_accepted_seq = task->_progress->_seq;
	Json::Value result;
	result["error"] = error;
	if (complete)
		result["complete"] = true;
	if (task->_callback)
		task->_callback(result);
}

bool DigestMatches(const boost::filesystem::path& path, const std::string& expected)
{
	//只有落盘内容与任务提供的摘要一致，才能提交正式文件。
	std::ifstream input(path.string(), std::ios::binary);
	std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(
	    EVP_MD_CTX_new(), &EVP_MD_CTX_free);
	if (!input || !context || EVP_DigestInit_ex(context.get(), EVP_md5(), nullptr) != 1)
		return false;
	std::array<char, 65536> buffer;
	while (input.read(buffer.data(), buffer.size()) || input.gcount() > 0) {
		if (EVP_DigestUpdate(context.get(), buffer.data(), input.gcount()) != 1)
			return false;
	}
	unsigned char digest[EVP_MAX_MD_SIZE];
	unsigned int size = 0;
	if (!input.eof() || EVP_DigestFinal_ex(context.get(), digest, &size) != 1)
		return false;
	constexpr char hex[] = "0123456789abcdef";
	std::string actual;
	for (unsigned int i = 0; i < size; ++i) {
		actual += hex[digest[i] >> 4];
		actual += hex[digest[i] & 15];
	}
	return actual == expected;
}

}

FileWorker::FileWorker()
{
	_work_thread = std::thread([this]() { //每个worker独占一个线程
		while (!_b_stop.load()) { //停服标志由Stop置位
			std::unique_lock<std::mutex> lock(_mtx); //保护任务队列
			_cv.wait(lock, [this] {
				return _b_stop.load() || !_task_que.empty(); //有任务或要停服才醒
			});

			if (_b_stop.load()) //停服优先，未处理的任务直接丢弃
				break;

			//取出任务后立刻解锁：写盘与数据库更新都不需要占着队列锁
			auto task = _task_que.front(); //先取队首
			_task_que.pop(); //再弹出，避免拷贝
			lock.unlock(); //后面的IO与数据库操作不占队列锁

			TaskCallback(task); //在本线程完成解码、写盘、回包
		}
	});
}

FileWorker::~FileWorker()
{
	Stop(); //析构时保证线程已join
}

bool FileWorker::PostTask(std::shared_ptr<FileTask> task)
{
	{
		std::lock_guard<std::mutex> lock(_mtx); //入队需要锁
		if (_b_stop.load() || _task_que.size() >= 48)
			return false;
		_task_que.push(std::move(task)); //移动所有权，避免引用计数开销
	}
	_cv.notify_one(); //唤醒一个等待中的worker
	return true;
}

void FileWorker::Stop()
{
	if (_b_stop.exchange(true)) //已经停过，重复调用直接返回
		return;
	_cv.notify_all(); //唤醒所有等待线程
	if (_work_thread.joinable()) //等待当前任务处理完
		_work_thread.join();
}

void FileWorker::TaskCallback(std::shared_ptr<FileTask> task)
{
	const auto& file_info = task->_progress;
	std::lock_guard<std::mutex> progress_lock(file_info->_mutex);
	if (LogicSystem::GetInstance()->GetFileInfo(task->_uid, task->_md5) != file_info ||
	    task->_seq != file_info->_seq + 1 || task->_seq > file_info->_accepted_seq) {
		Json::Value result;
		result["error"] = ResourceError::FileSeqInvalid;
		task->_callback(result);
		return;
	}

	//偏移必须与seq对应：分片为空、超长或与本片声明的 trans_size 对不上都拒收
	const std::string& data = task->_data;
	const long long expected_trans = static_cast<long long>(task->_seq - 1) * wire::fileChunkBytes +
	                                 static_cast<long long>(data.size());
	if (task->_seq < 1 || data.empty() || data.size() > wire::fileChunkBytes ||
	    expected_trans != task->_trans_size) {
		FinishTask(task, ResourceError::FileDataInvalid); //序号、长度、偏移任一项不符
		return;
	}

	const boost::filesystem::path file_path(task->_path);
	const auto final_path = file_path.parent_path() / task->_name;
	std::lock_guard<std::mutex> storage_lock(StoragePathLock(task->_uid, task->_name));
	bool reused = false;
	try {
		const bool final_exists =
		    (task->_seq == 1 || task->_last) && boost::filesystem::exists(final_path);
		//从文件系统获取实际大小。
		if (final_exists && (boost::filesystem::file_size(final_path) !=
		                            static_cast<boost::uintmax_t>(task->_total_size) ||
		                        !DigestMatches(final_path, task->_digest))) {
			if (task->_seq == 1)
				LogicSystem::GetInstance()->RemoveFileInfo(file_info); //清掉已经完成或取消的续传记录。
			FinishTask(task, ResourceError::FileDataInvalid);
			return;
		}
		reused = final_exists && task->_seq == 1;
		if (final_exists) {
			//新引用和群头像写回之间也享有完整的回收宽限期。
			boost::filesystem::last_write_time(final_path, std::time(nullptr));
			boost::system::error_code error;
			boost::filesystem::remove(file_path, error); //释放不再需要的本机文件。
		} else {
			//头像目录按uid分层，第一次上传时目录通常还不存在
			auto dir_path = file_path.parent_path(); //父目录
			//先检查实际文件是否还在磁盘上。
			if (!dir_path.empty() && !boost::filesystem::exists(dir_path)) {
				boost::filesystem::create_directories(dir_path); //首次上传时补建目录
			}

			std::ios::openmode mode = std::ios::binary; //文件按二进制写，避免换行转换
			mode |= (task->_seq == 1) ? std::ios::trunc : std::ios::app; //首片覆盖，其余追加
			if (task->_seq > 1) {
				const auto offset = static_cast<boost::uintmax_t>(file_info->_trans_size);
				const auto bytes = boost::filesystem::file_size(file_path); //从文件系统获取实际大小。
				if (bytes < offset) {
					FinishTask(task, ResourceError::FileOffsetInvalid);
					return;
				}
				if (bytes > offset)
					boost::filesystem::resize_file(file_path, offset);
			}
			std::ofstream outfile(task->_path, mode); //打开目标文件
			if (!outfile) { //目录权限或磁盘问题
				Log::Error() << "无法打开文件进行写入: " << task->_path;
				FinishTask(task, ResourceError::FileWritePermissionFailed);
				return;
			}

			outfile.write(data.data(), static_cast<std::streamsize>(data.size())); //写本片
			outfile.close();
			if (!outfile) { //写满磁盘或IO错误
				Log::Error() << "写入文件失败: " << task->_path;
				FinishTask(task, ResourceError::FileWritePermissionFailed);
				return;
			}
			//到达最后一片时，按这里的分支完成收尾。
			if (task->_last) {
				if (!DigestMatches(file_path, task->_digest)) {
					FinishTask(task, ResourceError::FileDataInvalid);
					return;
				}
				boost::filesystem::rename(file_path, final_path); //用改名提交当前文件位置。
			}
		}
	} catch (std::exception& e) { //文件系统异常不能逃出线程
		Log::Error() << "FileWorker exception: " << e.what();
		FinishTask(task, ResourceError::FileWritePermissionFailed);
		return;
	}

	const bool complete = task->_last || reused;
	if (complete && task->_avatar) {
		if (!UpdateAvatarInfo(task->_uid, task->_name)) {
			FinishTask(task, ErrorCodes::ServiceUnavailable);
			return;
		}
	} else if (complete && task->_chat_msg_id > 0) {
		//先尝试通知接收方所在的 ChatServer：它会回写消息状态并推送下载通知；
		//接收方离线或 RPC 不可用时直接写库，保证下次登录仍能看到“已上传”
		const bool notified = ChatGrpcClient::GetInstance()->NotifyImageReady(task->_chat_msg_id,
		    task->_uid, task->_touid, task->_thread_id, task->_name, task->_unique_id,
		    task->_total_size, task->_thread_type);
		if (!notified) {
			const bool updated = MysqlDao::GetInstance()->UpdateChatMessageStatus(
			    task->_chat_msg_id, task->_uid, task->_name);
			if (!updated) {
				Log::Error() << "update chat message status failed, id: " << task->_chat_msg_id;
				FinishTask(task, ErrorCodes::ServiceUnavailable);
				return;
			}
		}
	}

	file_info->_seq = task->_seq;
	file_info->_trans_size = task->_trans_size;
	file_info->_remaining.store(complete ? 0 : task->_total_size - task->_trans_size);
	file_info->_last_progress.store(std::chrono::steady_clock::now());
	if (complete)
		LogicSystem::GetInstance()->RemoveFileInfo(file_info); //清掉已经完成或取消的续传记录。
	else if (task->_seq == 1 || task->_seq % 16 == 0)
		LogicSystem::GetInstance()->SaveFileInfo(file_info); //同步保存服务端确认的续传位置。

	FinishTask(task, ErrorCodes::Success, reused);
}

bool FileWorker::UpdateAvatarInfo(int uid, const std::string& name)
{
	if (!MysqlDao::GetInstance()->UpdateUserIcon(uid, name)) { //先写user.icon
		Log::Error() << "update user icon failed, uid: " << uid;
		return false;
	}

	auto user_info = MysqlDao::GetInstance()->GetUser(uid); //取完整资料刷新缓存
	if (!user_info) {
		return true;
	}

	Json::Value base_root;
	base_root["uid"] = user_info->uid; //缓存字段与ChatServer登录回包一致
	base_root["name"] = user_info->name;
	base_root["email"] = user_info->email;
	base_root["nick"] = user_info->nick;
	base_root["desc"] = user_info->desc;
	base_root["sex"] = user_info->sex;
	base_root["icon"] = user_info->icon; //新头像文件名
	//与 ChatServer 的资料缓存共用 1 小时 TTL：头像文件名不会永久压在缓存里
	constexpr int kProfileTtlSeconds = 3600;
	const std::string profile_text = JsonToCompact(base_root);
	RedisMgr::GetInstance()->SetEx(UserProfileKey(uid), profile_text, kProfileTtlSeconds);
	RedisMgr::GetInstance()->SetEx(UserNameKey(user_info->name), profile_text, kProfileTtlSeconds);

	//头像文件名变了, 让 ChatServer 把新资料推给在线好友; 失败只记日志,
	//好友下次登录仍会从 2002 回包里拿到新的 icon 文件名
	if (!ChatGrpcClient::GetInstance()->BroadcastProfileChanged(uid)) {
		Log::Warn() << "broadcast avatar change failed, uid: " << uid;
	}
	return true;
}
