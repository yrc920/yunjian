#pragma once
//配置管理：读取工作目录下的 config.ini，按「段名 + 键名」取字符串
//
//服务按当前工作目录读取配置，因此每个服务必须从自己的产物目录启动；
//文件缺失或格式错误时构造函数抛异常，由 main 决定如何报错退出。
//

#include <boost/filesystem.hpp>
#include <map>
#include <string>

//一个 section 内的键值对；键不存在时返回空串
class SectionInfo
{
public:
	std::string operator[](const std::string& key) const { return GetValue(key); }

	//取当前配置段下的单个字段。缺省值由调用方决定。
	std::string GetValue(const std::string& key) const
	{
		auto iter = _section_datas.find(key); //准备iter，下面的处理使用这个值。
		if (iter == _section_datas.end())
			return "";
		return iter->second;
	}

private:
	friend class ConfigMgr;
	std::map<std::string, std::string> _section_datas; //段内按键名索引的配置文本。
};

class ConfigMgr
{
public:
	ConfigMgr(const ConfigMgr&) = delete;
	ConfigMgr& operator=(const ConfigMgr&) = delete;

	static ConfigMgr& Inst(); //全局唯一实例，首次调用时读取 cwd/config.ini

	//返回引用：配置解析后不再变更，避免每次读字段都复制整段 map；段不存在时返回空对象
	const SectionInfo& operator[](const std::string& section) const;
	//同时给出段名和字段名，便于读取不常用的配置。
	std::string GetValue(const std::string& section, const std::string& key) const;

	//文件落盘根目录：配置为空时退回到工作目录下的 storage
	boost::filesystem::path GetStoragePath() const;

private:
	ConfigMgr(); //从工作目录装入配置快照。读不到时由入口处理启动失败。

	std::map<std::string, SectionInfo> _config_map; //构造时按配置段整理，运行中只读。
};
