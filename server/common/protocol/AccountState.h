#pragma once

#include <string>

inline std::string ClosedAccountName(int uid)
{
	return "@deleted:" + std::to_string(uid);
}
