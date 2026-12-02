#pragma once
//聊天实例注册表：谁在线、地址是什么、当前承载多少会话
//实例启动时注册，定时续租；过期实例不参与登录选路
//

#include <string>
#include <vector>

inline constexpr int kInstanceHeartbeatSeconds = 30; //实例每 30 秒上报一次，过期实例退出选路。

struct InstanceInfo {
	std::string name; //已通过配置白名单登记的实例名。
	std::string host; //客户端可访问的地址
	std::string rpc_host; //实例间 RPC 使用的主机名
	int client_port = 0; //客户端连接的 TCP 端口
	int rpc_port = 0; //实例间 gRPC 端口
	int capacity = 0; //期望承载的会话数，用于加权调度
	int conns = 0; //未过期 TCP 连接数，含未登录
	int sessions = 0; //已认证会话数
	bool draining = false; //运维下线中，不再分配新登录
	long long started_at = 0; //实例注册时的时间戳，用于描述当前运行实例。
};

class InstanceRegistry
{
public:
	static InstanceRegistry& Inst(); //状态服务共享的实例注册入口。

	bool Allowed(const std::string& name) const; //实例名必须出现在配置的实例列表里

	//写入实例地址和容量，并返回它应使用的心跳间隔。
	bool Register(const std::string& name, const std::string& host, const std::string& rpc_host,
	    int client_port, int rpc_port, int capacity, int& heartbeat_seconds, bool& draining);
	bool Unregister(const std::string& name); //删除主动停机实例的注册项。
	//刷新负载和过期时间，把排空状态返回给实例。
	bool Heartbeat(const std::string& name, int conns, int sessions, bool& draining);
	//让指定实例停止接收新登录，同时保留宽限期。
	bool Drain(const std::string& name, int grace_seconds);

	bool Get(const std::string& name, InstanceInfo& info); //读取一个仍在有效期内的实例。
	std::vector<InstanceInfo> List(); //列出用于负载比较的实例快照。

	//选路：存活、未下线、地址完整，取 sessions/capacity 最小的一个
	bool Pick(InstanceInfo& info);

private:
	InstanceRegistry(); //从配置读取允许参与选路的实例名称。

	std::vector<std::string> _allowed; //聊天实例白名单，注册与心跳都要查这份名单。
};
