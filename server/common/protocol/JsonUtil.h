#pragma once

#include <json/json.h>
#include <memory>
#include <string>

//帧与 Redis 缓存共用紧凑 JSON，为会话列表和历史消息留足帧空间。
inline std::string JsonToCompact(const Json::Value& value)
{
	Json::StreamWriterBuilder builder;
	builder["indentation"] = "";
	builder["emitUTF8"] = true;
	return Json::writeString(builder, value);
}

//请求只读一个完整的 JSON 值。解析成功后，调用方按协议检查根节点类型。
inline bool JsonFromString(const std::string& text, Json::Value& out)
{
	if (text.find('\0') != std::string::npos)
		return false; //原始 NUL 不能出现在 JSON 文本，字符串内应按标准转义。
	Json::CharReaderBuilder builder; //在指定字节范围上解析，不把包体当成以零结尾的 C 字符串。
	builder["collectComments"] = false;
	builder["allowComments"] = false;
	builder["allowTrailingCommas"] = false;
	builder["failIfExtra"] = true;
	builder["rejectDupKeys"] = true;
	builder["stackLimit"] = 32;
	std::string errors;
	std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
	try {
		return reader->parse(text.data(), text.data() + text.size(), &out, &errors);
	} catch (const Json::Exception&) {
		return false; //嵌套超限时 JsonCpp 会抛异常，和其他格式错误一样拒绝。
	}
}
