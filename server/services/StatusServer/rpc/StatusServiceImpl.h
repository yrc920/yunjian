#pragma once
//状态服务实现：登录选路、会话租约、在线位置查询与实例注册
//

#include "message.grpc.pb.h"

#include <grpcpp/grpcpp.h>
#include <string>

using grpc::ServerContext;
using grpc::Status;
using message::StatusService;
using message::GetChatServerReq;
using message::GetChatServerRsp;
using message::AllocateSessionReq;
using message::AllocateSessionRsp;
using message::RenewSessionsReq;
using message::RenewSessionsRsp;
using message::ReleaseSessionReq;
using message::ReleaseSessionRsp;
using message::LogoutSessionReq;
using message::LogoutSessionRsp;
using message::LookupRouteReq;
using message::LookupRouteRsp;
using message::BatchLookupRouteReq;
using message::BatchLookupRouteRsp;
using message::RegisterInstanceReq;
using message::RegisterInstanceRsp;
using message::UnregisterInstanceReq;
using message::UnregisterInstanceRsp;
using message::DrainInstanceReq;
using message::DrainInstanceRsp;

class StatusServiceImpl final : public StatusService::Service
{
public:
	StatusServiceImpl(); //读取资源通道地址，登录选路时与聊天地址一起返回。

	//选择可接入的聊天实例，按请求类型校验或签发令牌。
	Status GetChatServer(
	    ServerContext* context, const GetChatServerReq* request, GetChatServerRsp* reply) override;
	//聊天实例持令牌登记会话，成功后获得租约世代号。
	Status AllocateSession(ServerContext* context, const AllocateSessionReq* request,
	    AllocateSessionRsp* reply) override;
	//批量续租并上报实例负载，分项返回被替换的会话。
	Status RenewSessions(
	    ServerContext* context, const RenewSessionsReq* request, RenewSessionsRsp* reply) override;
	//普通断连释放租约，令牌仍可用于自动登录。
	Status ReleaseSession(ServerContext* context, const ReleaseSessionReq* request,
	    ReleaseSessionRsp* reply) override;
	//通知已撤销凭据对应的聊天连接退出。
	Status DisconnectRevokedSession(
	    ServerContext*, const message::DisconnectRevokedSessionReq*, LogoutSessionRsp*) override;
	//主动退出时原子释放租约并吊销令牌。
	Status LogoutSession(
	    ServerContext* context, const LogoutSessionReq* request, LogoutSessionRsp* reply) override;
	//取得在线用户当前所在的聊天实例。
	Status LookupRoute(
	    ServerContext* context, const LookupRouteReq* request, LookupRouteRsp* reply) override;
	//为群广播一次查一批接收者的在线地址。
	Status BatchLookupRoute(ServerContext* context, const BatchLookupRouteReq* request,
	    BatchLookupRouteRsp* reply) override;
	//核对实例名单后登记监听地址、RPC 地址和容量。
	Status RegisterInstance(ServerContext* context, const RegisterInstanceReq* request,
	    RegisterInstanceRsp* reply) override;
	//移除主动停机的聊天实例。
	Status UnregisterInstance(ServerContext* context, const UnregisterInstanceReq* request,
	    UnregisterInstanceRsp* reply) override;
	//设置排空期限，选路时避开正在退出的实例。
	Status DrainInstance(
	    ServerContext* context, const DrainInstanceReq* request, DrainInstanceRsp* reply) override;

private:
	bool VerifyToken(int uid, const std::string& token); //比对 utoken_<uid>，只读
	bool IssueToken(int uid, std::string& token); //签发并写入带过期时间的令牌

	std::string _res_host; //资源服务器地址，随登录路由一起下发
	std::string _res_port; //与资源地址配套下发的客户端连接端口。
};
