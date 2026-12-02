#pragma once
//MySQL 健康熔断
//
//单条查询的超时由连接自己管（每条都带 deadline，见 MySqlSession）。熔断解决的是
//另一件事：数据库整体不响应时，不要让每个请求都去等满那一个 deadline。
//
//· 探针线程每 2 秒用**独立会话**做一次 SELECT 1，不占业务连接池；
//· 看门狗发现探针超过 3 秒没回来，就把熔断打开；
//· 取连接前问一次 AllowQuery()，打开时立刻返回失败（实测 1–2ms）；
//· 探针恢复成功后自动合闸，不用重启进程。

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

class MysqlGuard
{
public:
	static MysqlGuard& Instance(); //同一进程的数据库连接池共用一份健康状态。

	//probe 在探针线程里执行一次 SELECT 1：成功正常返回，失败抛异常
	void Start(std::function<void()> probe, const std::string& service_name);
	void Stop(); //停探针线程；卡在查询里时只置标志，线程自行退出

	//业务线程取连接前调用；false 表示熔断打开，应直接按"数据库暂不可用"返回
	bool AllowQuery();

private:
	MysqlGuard() = default;
	MysqlGuard(const MysqlGuard&) = delete;
	MysqlGuard& operator=(const MysqlGuard&) = delete;

	void ProbeLoop(); //周期探测独立 MySQL 会话，成功时允许业务继续取连接。
	void WatchdogLoop(); //探针长时间没有返回时打开熔断。

	std::function<void()> _probe; //启动时交入的健康查询。业务线程不会直接调用它。
	std::string _service; //区分不同进程的数据库健康日志。
	std::thread _probe_thread; //执行探针查询的线程。
	std::thread _watchdog_thread; //监控探针超时的线程。
	std::mutex _mutex; //串行化 Start 与 Stop。
	bool _started = false; //两条健康监控线程是否已启动。
	std::atomic<bool> _stop{false}; //两个循环观察同一个退出标志。
	std::atomic<bool> _open{false}; //为真时拒绝新的业务查询。
	std::atomic<long long> _probe_started_ms{0}; //0 表示当前没有探针在跑
	std::atomic<long long> _last_reject_log_ms{0}; //最近一次输出熔断日志的时间，用于限频。
};
