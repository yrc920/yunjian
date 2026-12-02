#pragma once
//日志：五个服务共用一套初始化
//
//两路输出——控制台（彩色）与轮转文件 logs/<服务名>.log；
//采用异步 logger：业务线程只把日志塞进队列，磁盘 I/O 由后台线程完成，
//消息路径与 IO 线程不会被写日志拖慢。进程退出前调用 Shutdown 刷盘。
//
//用法：
//Log::Init("ChatServer");          // main 开头，读 [Log] 配置
//spdlog::info("uid={} ...", uid);  // 需要结构化字段时直接写
//Log::Info() << "text " << value;
//Log::Shutdown();                  // main 退出前

#include <spdlog/spdlog.h>
#include <sstream>
#include <string>

namespace Log {

//读取 config.ini 的 [Log] 段并初始化；配置缺失时退回控制台 + info 级别
void Init(const std::string& service);
void Shutdown(); //刷盘并回收后台线程；重复调用安全

//作用域守卫：放在 main 里，任何 return 路径都会刷盘
struct Guard {
	~Guard() { Shutdown(); }
};

//收集一整行后按级别交给日志队列。
class Line
{
public:
	explicit Line(spdlog::level::level_enum level) : _level(level) {}
	~Line();

	Line(const Line&) = delete;
	Line& operator=(const Line&) = delete;

	template <typename T> Line& operator<<(const T& value)
	{
		_stream << value;
		return *this;
	}

private:
	spdlog::level::level_enum _level; //这一行最终提交给日志队列的级别。
	std::ostringstream _stream; //积攒流式写入的内容，析构时统一发送一条日志。
};

inline Line Debug()
{
	return Line(spdlog::level::debug);
}
inline Line Info()
{
	return Line(spdlog::level::info);
}
inline Line Warn()
{
	return Line(spdlog::level::warn);
}
inline Line Error()
{
	return Line(spdlog::level::err);
}
}
