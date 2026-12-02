#include "rpc/StatusGrpcClient.h"

#include "config/ConfigMgr.h"
#include "logging/Log.h"

#include <chrono>
#include <string>

//资源服务通过状态服务查询在线路由，用于向正确的聊天实例通知。

StatusGrpcClient::StatusGrpcClient()
{
	auto& cfg = ConfigMgr::Inst();
	const std::string host = cfg["StatusServer"]["Host"]; //读取服务地址。
	const std::string port = cfg["StatusServer"]["Port"]; //读取服务端口。
	if (host.empty() || port.empty()) {
		Log::Warn() << "[ResourceServer] 未配置 [StatusServer]，在线位置查询将不可用";
		return;
	}
	auto channel = grpc::CreateChannel(host + ":" + port, grpc::InsecureChannelCredentials());
	_stub = message::StatusService::NewStub(channel);
}

bool StatusGrpcClient::LookupRoute(int uid, std::string& instance)
{
	instance.clear(); //清空实例名。
	if (uid <= 0 || !_stub)
		return false;

	message::LookupRouteReq request;
	request.set_uid(uid);
	message::LookupRouteRsp response;

	grpc::ClientContext context;
	//查询只是推送的前置条件，失败就让调用方跳过实时通知，消息已经在库里
	context.set_deadline(std::chrono::system_clock::now() + std::chrono::milliseconds(800));

	const grpc::Status status = _stub->LookupRoute(&context, request, &response);
	if (!status.ok() || response.error() != 0 || !response.online())
		return false;

	instance = response.instance();
	return !instance.empty();
}
