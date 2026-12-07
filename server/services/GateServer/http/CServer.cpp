#include "http/CServer.h"

#include "http/HttpConnection.h"
#include "logging/Log.h"
#include "network/IOContextPool.h"

#include <exception>
#include <memory>
#include <utility>

//监听器把新接入的 socket 交给 HttpConnection。同一次接入完成后再安排下一次 accept。

namespace {
constexpr int kMaxGatewayConnections = 512;
}

CServer::CServer(net::io_context& ioc, unsigned short& port, std::shared_ptr<TlsContext> tls)
    : _acceptor(ioc, tcp::endpoint(tcp::v4(), port)), _tls(std::move(tls))
{
	//acceptor:监听服务器所有地址对应端口的连接
}

void CServer::Start()
{
	auto self = shared_from_this();
	//从IOContextPool中获取一个io_context对象
	auto& io_context = IOContextPool::GetInstance()->GetIOContext();
	//创建一个新的HttpConnection对象, 用于监听和管理；_tls 为空就是明文连接
	std::shared_ptr<HttpConnection> new_con = std::make_shared<HttpConnection>(io_context, _tls);

	//异步接受连接, 先用HttpConnection的socket来监听连接,
	_acceptor.async_accept(new_con->GetSocket(), [self, new_con](beast::error_code ec) {
		try {
			//出错放弃这链接, 继续监听其他链接
			//接入出现错误后让这一轮退出，是否再挂接入由监听器控制。
			if (ec) {
				self->Start();
				return;
			}

			//成功接受连接后, 由HttpConnection对象来管理这个连接, 开始处理连接
			if (self->_active.load() < kMaxGatewayConnections) {
				++self->_active;
				new_con->Start([self] { --self->_active; });
			}

			self->Start();
		} catch (std::exception& exp) {
			Log::Error() << "accept loop failed: " << exp.what();
		}
	});
}
