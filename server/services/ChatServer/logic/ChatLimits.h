#pragma once

#include <cstddef>
#include <string>

//聊天字段长度按 UTF-8 字符计数，标签数量和群容量则按实际项控制。

inline constexpr int kMaxTagLen = 12; //单个好友标签最多 12 个字符
inline constexpr int kMaxTagCount = 10; //一个好友最多 10 个标签
inline constexpr int kMaxGroupMember = 200; //单个群的人数上限，建群邀请与后续加人都按它校验
inline constexpr int kMaxCreateGroupMember =
    50; //一次建群最多勾选的好友数，避免单帧超过 TCP 请求体上限

//按 UTF-8 编码统计字符数: 只数首字节, 后续的 10xxxxxx 续字节跳过
//数据库列宽以字符为单位, 直接比较 std::string 的 size() 会把一个汉字算成 3 个
inline std::size_t Utf8CharCount(const std::string& text)
{
	std::size_t count = 0;
	for (unsigned char ch : text) {
		if ((ch & 0xC0) != 0x80)
			++count;
	}
	return count;
}
