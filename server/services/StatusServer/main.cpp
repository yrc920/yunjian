#include "config/ConfigMgr.h"
#include "logging/Log.h"
#include "rpc/ChatControlClient.h"
#include "rpc/StatusServiceImpl.h"

#include <boost/asio/io_context.hpp>
#include <boost/asio/signal_set.hpp>
#include <csignal>
#include <exception>
#include <memory>
#include <spdlog/spdlog.h>
#include <string>
#include <thread>

//运行状态服务的 gRPC 入口，退出时收束跨实例通知线程。

int main(int argc, char** argv)
{
	Log::Init("StatusServer"); //日志最先初始化，后面所有启动信息都走这里
	Log::Guard log_guard; //任何 return 路径都会刷盘
	auto& cfg = ConfigMgr::Inst();
	//构建服务器地址
	std::string server_address(cfg["StatusServer"]["Host"] + ":" + cfg["StatusServer"]["Port"]);

	try {
		StatusServiceImpl service; //创建服务实例
		grpc::ServerBuilder builder; //创建gRPC服务器构建器

		//监听端口和添加服务
		builder.AddListeningPort(server_address, grpc::InsecureServerCredentials());
		builder.RegisterService(&service);

		std::unique_ptr<grpc::Server> server(builder.BuildAndStart()); //构建并启动gRPC服务器
		//端口占用等原因可能使BuildAndStart返回空指针，启动失败时直接退出，不能继续调用Wait或Shutdown
		if (!server) {
			Log::Error() << "Cannot start gRPC server on " << server_address;
			return EXIT_FAILURE;
		}
		spdlog::info("grpc listening on {}", server_address);

		boost::asio::io_context io_context; //创建Boost.Asio的io_context
		boost::asio::signal_set signals(io_context, SIGINT, SIGTERM); //创建signal_set用于捕获SIGINT

		//设置异步等待SIGINT信号
		signals.async_wait([&server](const boost::system::error_code& error, int signal_number) {
			if (!error) {
				Log::Info() << "Shutting down server...";
				server->Shutdown(); //优雅地关闭服务器
			}
		});

		//单独运行信号处理，主线程在Wait中等待服务结束
		std::thread signal_thread([&io_context]() { io_context.run(); });

		server->Wait(); //等待服务器关闭
		//先把已排队的踢人通知处理完，再释放 io_context
		//状态 RPC 已停，等在途的跨实例断开通知完成后再退出。
		ChatControlClient::Inst().Shutdown();
		io_context.stop();
		//信号线程引用了局部io_context，必须等线程退出后才能离开作用域，不能让线程访问已析构的对象
		signal_thread.join(); //停止io_context
	} catch (std::exception const& e) {
		Log::Error() << "Error: " << e.what();
		return EXIT_FAILURE;
	}
	return 0;
}
