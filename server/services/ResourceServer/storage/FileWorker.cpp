#include "storage/FileWorker.h"
#include "rpc/ChatGrpcClient.h"
#include "transfer/LogicSystem.h"
#include "storage/MysqlDao.h"
#include "cache/RedisMgr.h"
#include "protocol/const.h"
#include "protocol/JsonUtil.h"
#include <boost/filesystem.hpp>
#include <json/json.h>
#include <fstream>
#include <iostream>
#include "logging/Log.h"

namespace {

//文件线程只把结果放进Json，回包字段由逻辑层的回调补齐
void FinishTask(const std::shared_ptr<FileTask>& task, int error)
{
	//写盘失败时把“已接收序号”退回落盘位置，客户端重传这一片不会因为窗口超前面被拒
	if (error != ErrorCodes::Success)
		task->_progress->_accepted_seq = task->_progress->_seq;
	Json::Value result;
	result["error"] = error;
	if (task->_callback)
		task->_callback(result);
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

void FileWorker::PostTask(std::shared_ptr<FileTask> task)
{
	{
		std::lock_guard<std::mutex> lock(_mtx); //入队需要锁
		if (_b_stop.load()) //停服后不再接收新任务
			return;
		_task_que.push(std::move(task)); //移动所有权，避免引用计数开销
	}
	_cv.notify_one(); //唤醒一个等待中的worker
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
	if (LogicSystem::GetInstance()->GetFileInfo(task->_uid, task->_md5) != file_info
		|| task->_seq != file_info->_seq + 1 || task->_seq > file_info->_accepted_seq) {
		Json::Value result;
		result["error"] = ResourceError::FileSeqInvalid;
		task->_callback(result);
		return;
	}

	//偏移必须与seq对应：分片为空、超长或与本片声明的 trans_size 对不上都拒收
	const std::string& data = task->_data;
	const long long expected_trans = static_cast<long long>(task->_seq - 1) * MAX_FILE_LEN
		+ static_cast<long long>(data.size());
	if (task->_seq < 1 || data.empty() || data.size() > MAX_FILE_LEN
		|| expected_trans != task->_trans_size) {
		FinishTask(task, ResourceError::FileDataInvalid); //序号、长度、偏移任一项不符
		return;
	}

	const boost::filesystem::path file_path(task->_path);
	const auto final_path = file_path.parent_path() / task->_name;
	try {
		const bool final_exists = task->_last && task->_seq > 1 && !boost::filesystem::exists(file_path)
			&& boost::filesystem::exists(final_path)
			&& boost::filesystem::file_size(final_path) == static_cast<boost::uintmax_t>(task->_total_size);
		if (!final_exists) {
			//头像目录按uid分层，第一次上传时目录通常还不存在
			auto dir_path = file_path.parent_path(); //父目录
			if (!dir_path.empty() && !boost::filesystem::exists(dir_path)) {
				boost::filesystem::create_directories(dir_path); //首次上传时补建目录
			}

			std::ios::openmode mode = std::ios::binary; //文件按二进制写，避免换行转换
			mode |= (task->_seq == 1) ? std::ios::trunc : std::ios::app; //首片覆盖，其余追加
			if (task->_seq > 1) {
				const auto offset = static_cast<boost::uintmax_t>(file_info->_trans_size);
				const auto bytes = boost::filesystem::file_size(file_path);
				if (bytes < offset) {
					FinishTask(task, ResourceError::FileOffsetInvalid);
					return;
				}
				if (bytes > offset)
					boost::filesystem::resize_file(file_path, offset);
			}
			std::ofstream outfile(task->_path, mode); //打开目标文件
			if (!outfile) { //目录权限或磁盘问题
				LOG_ERROR << "无法打开文件进行写入: " << task->_path;
				FinishTask(task, ResourceError::FileWritePermissionFailed);
				return;
			}

			outfile.write(data.data(), static_cast<std::streamsize>(data.size())); //写本片
			outfile.close();
			if (!outfile) { //写满磁盘或IO错误
				LOG_ERROR << "写入文件失败: " << task->_path;
				FinishTask(task, ResourceError::FileWritePermissionFailed);
				return;
			}
			if (task->_last)
				boost::filesystem::rename(file_path, final_path);
		}
	}
	catch (std::exception& e) { //文件系统异常不能逃出线程
		LOG_ERROR << "FileWorker exception: " << e.what();
		FinishTask(task, ResourceError::FileWritePermissionFailed);
		return;
	}

	if (task->_last && task->_avatar) {
		if (!UpdateAvatarInfo(task->_uid, task->_name)) {
			FinishTask(task, ErrorCodes::ServiceUnavailable);
			return;
		}
	}
	else if (task->_last && task->_chat_msg_id > 0) { //聊天图片全部落盘
		//先尝试通知接收方所在的 ChatServer：它会回写消息状态并推送下载通知；
		//接收方离线或 RPC 不可用时直接写库，保证下次登录仍能看到“已上传”
		const bool notified = ChatGrpcClient::GetInstance()->NotifyImageReady(
			task->_chat_msg_id, task->_uid, task->_touid, task->_thread_id, task->_name,
			task->_unique_id, task->_total_size, task->_thread_type);
		if (!notified) {
			const bool updated = MysqlDao::GetInstance()->UpdateChatMessageStatus(
				task->_chat_msg_id, task->_uid, task->_name);
			if (!updated) {
				LOG_ERROR << "update chat message status failed, id: " << task->_chat_msg_id;
				FinishTask(task, ErrorCodes::ServiceUnavailable);
				return;
			}
		}
	}

	file_info->_seq = task->_seq;
	file_info->_trans_size = task->_trans_size;
	file_info->_last_progress.store(std::chrono::steady_clock::now());
	if (task->_last)
		LogicSystem::GetInstance()->RemoveFileInfo(file_info);
	else if (task->_seq == 1 || task->_seq % 16 == 0)
		LogicSystem::GetInstance()->SaveFileInfo(file_info);

	FinishTask(task, ErrorCodes::Success); //通知逻辑线程回包
}

bool FileWorker::UpdateAvatarInfo(int uid, const std::string& name)
{
	if (!MysqlDao::GetInstance()->UpdateUserIcon(uid, name)) { //先写user.icon
		LOG_ERROR << "update user icon failed, uid: " << uid;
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
	RedisMgr::GetInstance()->SetEx(USER_BASE_INFO + std::to_string(uid),
		profile_text, kProfileTtlSeconds);
	RedisMgr::GetInstance()->SetEx(NAME_INFO + user_info->name,
		profile_text, kProfileTtlSeconds);

	//头像文件名变了, 让 ChatServer 把新资料推给在线好友; 失败只记日志,
	//好友下次登录仍会从 2002 回包里拿到新的 icon 文件名
	if (!ChatGrpcClient::GetInstance()->BroadcastProfileChanged(uid)) {
		LOG_WARN << "broadcast avatar change failed, uid: " << uid;
	}
	return true;
}
