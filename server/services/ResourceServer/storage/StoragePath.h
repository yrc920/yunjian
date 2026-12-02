#pragma once

#include <array>
#include <functional>
#include <mutex>
#include <string>

//临时分片文件写完后改名为正式资源。
inline constexpr char kUploadPartSuffix[] = ".part";

inline std::mutex& StoragePathLock(int owner, const std::string& name)
{
	static std::array<std::mutex, 256> locks;
	const auto key = std::hash<std::string>{}(name) ^ static_cast<unsigned int>(owner);
	return locks[key % locks.size()];
}
