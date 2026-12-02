#pragma once
//MySQL 会话层：Boost.MySQL（经典协议 3306）之上的同步门面
//
//每次查询都带 deadline：到点用 Asio 的操作级取消中断当前操作，而不是判死连接。
//被取消的连接协议状态未知，标记为污染，归还时由池丢弃并补建新的；其余连接不受影响，
//因此数据库卡住时最多损失一个 deadline 的等待。
//
//接口形状：sql / bind / execute / fetchOne / get<T> / isNull /
//startTransaction / commit / rollback。

#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/mysql.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

//所有数据库错误统一抛这个，DAO 只需捕获这一种
class MysqlError : public std::runtime_error
{
public:
	explicit MysqlError(const std::string& message) : std::runtime_error(message) {}
};

//绑定参数：现有 SQL 只用到整型与字符串
class MysqlParam
{
public:
	//非 explicit：bind() 直接收 std::string / int 等，DAO 里不用写 MysqlParam{}
	template <typename T, std::enable_if_t<std::is_integral_v<std::decay_t<T>>, int> = 0>
	MysqlParam(T value) : _int(static_cast<std::int64_t>(value))
	{
	}
	MysqlParam(const std::string& value) : _text(value) {}
	MysqlParam(std::string_view value) : _text(std::string(value)) {}
	MysqlParam(const char* value) : _text(value ? value : "") {}

	//把参数转成驱动可绑定的字段，文本和整数保持各自的类型。
	boost::mysql::field ToField() const
	{
		//字符串参数存在时按文本类型传给数据库，否则传整数值。
		if (_text)
			return boost::mysql::field(std::string_view(*_text));
		return boost::mysql::field(_int);
	}

private:
	std::int64_t _int = 0; //没有字符串时使用的整数参数。
	std::optional<std::string> _text; //保存字符串副本，执行 SQL 前保持绑定值有效。
};

//单元格：isNull 判断空值，get<T> 按类型取值
class MysqlValue
{
public:
	MysqlValue() = default;
	explicit MysqlValue(boost::mysql::field_view value) : _value(value) {}

	//在转成具体 C++ 类型前保留数据库 NULL 的判断入口。
	bool isNull() const { return _value.is_null(); }

	template <typename T> T get() const;

private:
	boost::mysql::field_view _value{}; //列的视图。引用的行须活到此次取值完成。
};

//一行结果：operator[] 取列，isNull 表示没有取到行。
//刻意持有 boost::mysql::row 而不是 row_view：DAO 里常见
//auto row = session.sql(...).execute().fetchOne(); 这种写法，
//结果是临时对象，视图会在表达式结束时悬空
class MysqlRow
{
public:
	MysqlRow() = default;
	explicit MysqlRow(boost::mysql::row_view row) : _row(row), _null(false) {}

	bool isNull() const { return _null; }
	MysqlValue operator[](std::size_t index) const { return MysqlValue(_row.at(index)); }

private:
	boost::mysql::row _row; //保存一行拥有所有权的数据，结果集释放后仍可读。
	bool _null = true; //没有取到行时为真。
};

//结果集：fetchOne 逐行读取，另带影响行数
class MysqlResult
{
public:
	explicit MysqlResult(boost::mysql::results results) : _results(std::move(results)) {}

	MysqlRow fetchOne(); //取下一行的副本；已经读完时返回空行。
	//用于区分更新是否实际改到了记录。
	std::uint64_t getAffectedItemsCount() const { return _results.affected_rows(); }

private:
	boost::mysql::results _results; //本次执行返回的数据与影响行数。
	std::size_t _index = 0; //下次 fetchOne 从这一行开始。
};

class MysqlSession;

//一条待执行语句：sql(...).bind(a).bind(b).execute()
class MysqlStatement
{
public:
	MysqlStatement(MysqlSession& session, std::string text)
	    : _session(session), _text(std::move(text))
	{
	}

	//按 SQL 占位符的顺序附加一个参数。
	MysqlStatement& bind(MysqlParam value)
	{
		_params.push_back(std::move(value)); //把这一个参数追加到预处理语句的绑定顺序。
		return *this;
	}

	MysqlResult execute(); //在创建语句的连接上执行，并返回有所有权的结果。

private:
	MysqlSession& _session; //提供执行器和预处理语句缓存，本对象不拥有连接。
	std::string _text; //带参数占位符的原始 SQL。
	std::vector<MysqlParam> _params; //按占位符顺序持有绑定参数。
};

//连接参数：地址、账号、库名与单条查询的 deadline
struct MysqlConnectOptions {
	std::string host = "127.0.0.1";
	unsigned port = 3306;
	std::string user = "root";
	std::string password;
	std::string schema;
	std::chrono::milliseconds query_timeout{5000}; //单次网络操作的等待上限。
};

//一条到 MySQL 的会话：持有自己的 io_context，deadline 用操作级取消实现
class MysqlSession
{
public:
	explicit MysqlSession(MysqlConnectOptions options); //保存连接参数。实际连接由 Connect 建立。
	~MysqlSession(); //关闭连接并释放该连接的执行上下文。

	MysqlSession(const MysqlSession&) = delete;
	MysqlSession& operator=(const MysqlSession&) = delete;

	bool Connect(); //建连并设置会话级上限；失败返回 false
	//超时取消过的连接协议状态未知，不再复用：IsOpen 返回 false，池会换一条新的
	bool IsOpen() const { return _open && !_tainted; }
	bool Ping(); //连通性探测，给巡检与健康检查用

	//在当前会话创建一个可继续 bind 的语句。
	MysqlStatement sql(std::string text) { return MysqlStatement(*this, std::move(text)); }
	//接下来这条连接上的读写进入同一事务。
	void startTransaction() { Execute("START TRANSACTION", {}); }
	//提交事务内的改动。
	void commit() { Execute("COMMIT", {}); }
	//业务校验失败或落库异常时放弃未提交的改动。
	void rollback() { Execute("ROLLBACK", {}); }

	//复用预处理语句完成本次查询。失败抛 MysqlError。
	MysqlResult Execute(const std::string& text, const std::vector<MysqlParam>& params);

private:
	MysqlConnectOptions _options; //当前连接的地址、认证和查询超时配置。
	boost::asio::io_context _context; //同步接口在自己的事件循环里等待网络结果。
	boost::mysql::any_connection _connection; //实际的 MySQL 协议连接，随会话释放。
	//同一条 SQL 只准备一次；DAO 里的语句是固定集合，连接生命周期内复用
	std::unordered_map<std::string, boost::mysql::statement> _statements;
	bool _open = false; //连接已建立并可接受 SQL。
	bool _tainted = false; //取消等异常后协议状态不确定，连接不能放回池。
};

//取值统一走转换函数：库里的 id 列多为 unsigned，直接 as_int64 会抛 bad_value_access；
//NULL 返回 0 / 空串，调用方按"没有值"处理
std::int64_t MysqlFieldToInt64(const boost::mysql::field_view& value);
std::string MysqlFieldToString(const boost::mysql::field_view& value);

template <> inline int MysqlValue::get<int>() const
{
	return static_cast<int>(MysqlFieldToInt64(_value));
}
template <> inline std::int64_t MysqlValue::get<std::int64_t>() const
{
	return MysqlFieldToInt64(_value);
}
template <> inline std::string MysqlValue::get<std::string>() const
{
	return MysqlFieldToString(_value);
}
