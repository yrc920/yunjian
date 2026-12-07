#pragma once
//JSON 序列化：上网络的帧与进 Redis 的缓存统一用紧凑格式
//
//toStyledString() 会输出换行与四空格缩进，一个十几个字段的对象能多出几十字节。
//聊天帧的长度字段只有 2 字节（上限 64KB），会话列表与历史消息页本来就贴着上限，
//缩进会提前触发 ResponseTooLarge；Redis 缓存里更是白占内存。
//

#include <json/json.h>
#include <memory>
#include <string>

//只去掉空白，字段内容与类型不变，客户端的解析结果完全一致

//长连接与 RPC 共用紧凑 JSON。解析失败留给协议入口转成对应错误码。

inline std::string JsonToCompact(const Json::Value& value)
{
	Json::StreamWriterBuilder builder; //禁用 JSON 缩进，避免在长连接中发送不需要的空白。
	builder["indentation"] = "";
	builder["emitUTF8"] = true;
	return Json::writeString(builder, value);
}

//统一解析入口：Json::Reader 已废弃，各处自己拼 CharReader 又容易漏掉错误串。
//解析失败返回 false，out 不保证是对象；调用方仍需检查 isObject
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
