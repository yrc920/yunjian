#include "protocol/MsgNode.h"

#include "protocol/Protocol.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

//聊天发送节点按固定头长度分配一次缓冲，包头和正文随后一起写出。

MsgNode::MsgNode(std::size_t max_len) : _cur_len(0), _total_len(max_len)
{
	_data = new char[_total_len + 1](); //分配内存，并初始化为0
	_data[_total_len] = '\0'; //确保数据以null结尾，方便字符串处理
}

MsgNode::~MsgNode()
{
	delete[] _data; //这个对象在退出时释放自己持有的状态。
}

RecvNode::RecvNode(std::size_t max_len, std::uint16_t msg_id) : MsgNode(max_len), _msg_id(msg_id)
{
}

SendNode::SendNode(const char* msg, std::size_t max_len, std::uint16_t msg_id)
    : MsgNode(max_len + wire::chatHeaderBytes)
{
	//先发送id, 转为网络字节序
	std::uint16_t msg_id_host = boost::asio::detail::socket_ops::host_to_network_short(msg_id);
	memcpy(_data, &msg_id_host, wire::messageIdBytes); //直接按帧字段的宽度复制指定字节。
	//转为网络字节序；长度字段是 2 字节，调用方保证 max_len <= 65531
	std::uint16_t max_len_host =
	    boost::asio::detail::socket_ops::host_to_network_short(static_cast<std::uint16_t>(max_len));
	//直接按帧字段的宽度复制指定字节。
	memcpy(_data + wire::messageIdBytes, &max_len_host, wire::chatLengthBytes);
	//直接按帧字段的宽度复制指定字节。
	memcpy(_data + wire::messageIdBytes + wire::chatLengthBytes, msg, max_len);
}
