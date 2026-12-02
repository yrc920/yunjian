#pragma once

#include <array>
#include <functional>
#include <mutex>
#include <string>

//临时分片文件写完后改名为正式资源。

//写入、读取和回收同一个资源时使用同一个锁槽；临时文件只有提交后才改成正式名称。

inline constexpr char kUploadPartSuffix[] = ".part";

inline std::mutex& StoragePathLock(int owner, const std::string& name)
{
	//相同资源总是映射到同一条带锁，读取、写入和清理不能彼此交叉。
	static std::array<std::mutex, 256> locks;
	const auto key = std::hash<std::string>{}(name) ^ static_cast<unsigned int>(owner);
	return locks[key % locks.size()];
}
