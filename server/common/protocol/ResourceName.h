#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string_view>

//聊天元数据和资源通道共用名称规则，消息先入库，资源稍后才写到磁盘。
namespace resource_frame {
inline constexpr std::size_t MAX_NAME_LEN = 128;

inline bool IsMd5(std::string_view value)
{
	return value.size() == 32 && std::all_of(value.begin(), value.end(),
	    [](unsigned char ch) { return std::isxdigit(ch) != 0; });
}

inline bool IsSafeName(std::string_view name)
{
	if (name.empty() || name.size() > MAX_NAME_LEN || name.front() == '.' || name.back() == '.' ||
	    name.back() == ' ' || name.find_first_of("/\\:<>\"|?*") != std::string_view::npos)
		return false;
	return std::none_of(name.begin(), name.end(), [](unsigned char ch) { return ch < 32 || ch == 127; });
}
} // namespace resource_frame
