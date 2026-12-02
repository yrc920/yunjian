#include "protocol/MsgNode.h"

#include "protocol/Protocol.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

MsgNode::MsgNode(std::size_t max_len) : _cur_len(0), _total_len(max_len)
{
	_data = new char[_total_len + 1](); //多1字节给'\0'
	_data[_total_len] = '\0';
}

MsgNode::~MsgNode()
{
	delete[] _data;
}

RecvNode::RecvNode(std::size_t max_len, std::uint16_t msg_id) : MsgNode(max_len), _msg_id(msg_id)
{
} //只分配包体

SendNode::SendNode(const char* msg, std::size_t max_len, std::uint16_t msg_id)
    : MsgNode(max_len + wire::fileHeaderBytes) //预留6字节头
{
	std::uint16_t id_be = boost::asio::detail::socket_ops::host_to_network_short(msg_id); //网络序ID
	memcpy(_data, &id_be, wire::messageIdBytes);

	std::uint32_t len_be = boost::asio::detail::socket_ops::host_to_network_long(
	    static_cast<std::uint32_t>(max_len)); //4字节网络序长度
	memcpy(_data + wire::messageIdBytes, &len_be, wire::fileLengthBytes);

	memcpy(_data + wire::fileHeaderBytes, msg, max_len); //拷贝JSON包体
}
