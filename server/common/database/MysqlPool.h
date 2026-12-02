#pragma once
//MySQL 连接池与借出句柄
//
//借出即 RAII：Acquire() 返回的句柄在析构时自动归还，调用方不需要写归还语句。
//归还时由池判断连接能否复用——deadline 取消过的会话标记为污染，直接丢弃并补建。
//取连接前先过健康熔断，数据库整体不响应时立即失败而不是排队等满一个 deadline。

#include "database/MysqlSession.h"

#include <condition_variable>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>

struct MysqlPoolOptions : MysqlConnectOptions {
	int pool_size = 5; //单个服务进程的连接容量。
	std::string service_name; //日志前缀，如 ChatServer
};

//从 [Mysql] 段读连接参数：Host/Port/User/Passwd/Schema，可选 QueryTimeoutMs/PoolSize
MysqlPoolOptions MysqlPoolOptionsFromConfig(int default_pool_size, const std::string& service_name);

class MysqlPool;

//池里借出的一条连接：不可拷贝，析构即归还
class MysqlConnection
{
public:
	MysqlConnection() = default;
	//接管池借出的一条会话，使用完毕须交还同一个池。
	MysqlConnection(MysqlPool* pool, std::unique_ptr<MysqlSession> session);
	~MysqlConnection(); //归还仍持有的会话，损坏的连接由池判断是否丢弃。

	MysqlConnection(const MysqlConnection&) = delete;
	MysqlConnection& operator=(const MysqlConnection&) = delete;
	MysqlConnection(MysqlConnection&& other) noexcept; //移动时转移归还责任。
	MysqlConnection& operator=(MysqlConnection&& other) noexcept;

	//只有成功借到会话，借出句柄才可用。
	explicit operator bool() const { return static_cast<bool>(_session); }
	MysqlSession& operator*() const { return *_session; }
	MysqlSession* operator->() const { return _session.get(); }
	MysqlSession* Get() const { return _session.get(); } //传给需要裸指针的辅助函数

private:
	void Reset(); //提前归还手里的会话，并清空句柄。

	MysqlPool* _pool = nullptr; //会话需要归还到的池，句柄不拥有它。
	std::unique_ptr<MysqlSession> _session; //当前借到的会话。空句柄表示借出失败。
};

class MysqlPool
{
public:
	explicit MysqlPool(MysqlPoolOptions options); //按配置建立数据库连接，并启动巡检。
	~MysqlPool(); //停巡检、释放空闲连接，并结束池的生命周期。

	MysqlPool(const MysqlPool&) = delete;
	MysqlPool& operator=(const MysqlPool&) = delete;

	MysqlConnection Acquire(); //有界等待（1 秒）；熔断打开或池已停止时返回空句柄
	void Close(); //唤醒等待借连接的线程，再释放池内连接。

private:
	//池内一格：会话本身 + 上次活跃时间（决定巡检时要不要 ping）
	struct Slot {
		std::unique_ptr<MysqlSession> session;
		long long last_oper_time = 0; //上次借还或探活时间，单位取连接池使用的时钟。
	};

	friend class MysqlConnection;
	void Return(std::unique_ptr<MysqlSession> session); //句柄析构时调用
	std::unique_ptr<Slot> CreateSlot(); //新建并连接一条会话，失败不加入空闲队列。
	bool RefillOne(); //按需补一条，容量上限 pool_size
	void CheckLoop(); //等待巡检间隔或补池通知，退出前不再接收新任务。
	void CheckConnections(); //在队列外探查到期连接，检查结果再写回连接池。

	MysqlPoolOptions _options; //建连参数和容量配置。
	std::queue<std::unique_ptr<Slot>> _pool; //空闲且能借出的连接。
	std::mutex _mutex; //保护队列、关闭标志和连接计数。
	std::condition_variable _cond; //让取连接的线程等待归还或停池。
	std::condition_variable _check_cond; //空闲连接损坏或需要补齐时唤醒巡检。
	int _connection_count = 0; //已经建立的连接数，含借出在外的会话。
	bool _stopped = false; //池停止后，迟到的归还直接销毁连接。
	bool _check_requested = false; //有补池或探活工作需要尽快处理。
	std::thread _check_thread; //在后台进行检查和补池。
};
