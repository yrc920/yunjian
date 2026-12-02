#pragma once
//资源服务器使用的数据结构
//

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>

struct UserInfo {
	UserInfo() : name(""), uid(0), email(""), nick(""), desc(""), sex(0), icon("") {}

	std::string name;
	int uid;
	std::string email;
	std::string nick;
	std::string desc;
	int sex;
	std::string icon;
};

//一次上传的服务器端进度，内存与Redis保存同一份内容
struct FileInfo {
	std::mutex _mutex; //保护同一上传的分片接收和落盘状态。
	std::atomic<std::chrono::steady_clock::time_point> _last_progress{
	    std::chrono::steady_clock::now()};
	std::string _md5; //客户端给出的内容摘要，与账号一起定位续传记录。
	std::string _digest; //用来核对上传内容的额外摘要。
	std::string _name; //正式资源名称。
	std::string _file_path; //正在写入或已经落盘的资源路径。
	int _uid = 0; //资源上传者 UID，也是存储目录的归属。
	int _seq = 0; //已落盘的最后一片
	int _accepted_seq = 0; //逻辑线程已接收的序号；窗口发送时可比落盘进度超前
	long long _total_size = 0;
	long long _message_id = 0;
	std::atomic<long long> _remaining{0}; //还没有完成的文件字节数。
	long long _trans_size = 0;
	bool _avatar = false; //标识头像任务，完成时更新资料而不是聊天消息。
};
