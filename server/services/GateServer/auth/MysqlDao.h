#pragma once
//数据库访问对象类, 用于封装对MySQL数据库的操作
//

#include "util/Singleton.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <utility>
#include <vector>
class MysqlPool; //MySQL连接池（common/MysqlPool.h）
struct UserInfo; //用户信息结构体, 包含用户名、密码、用户ID和邮箱(前置声明)

class MysqlDao : public Singleton<MysqlDao>
{
	friend class Singleton<MysqlDao>; //基类创建实例时需要访问私有构造函数
public:
	//注册用户, 返回用户ID, 如果注册失败则返回-1
	int RegUser(const std::string& name, const std::string& email, const std::string& pwd);
	//校验账号归属并写入新密码。revoke 用来撤销原会话的认证状态。
	int ResetPassword(const std::string& name, const std::string& email,
	    const std::string& password, int& uid, const std::function<int(int)>& revoke);
	//签发令牌前再次确认密码记录仍和刚通过校验的一致。
	bool WithCurrentCredential(const UserInfo& user, const std::function<void()>& issue);
	bool Ping(); //连通性探测：健康检查用，失败说明连接池或数据库不可用

	//检查用户名和密码是否匹配, 如果匹配则将用户信息存储在userInfo中。
	//db_error 区分"数据库不可用"与"密码错误"，前者不能计入登录失败次数
	bool CheckPwd(
	    const std::string& email, const std::string& pwd, UserInfo& userInfo, bool& db_error);
	//确认密码和名下群归属，在写入注销状态前撤销登录凭据。
	int CloseAccount(int uid, const std::string& password,
	    std::vector<std::pair<long long, std::string>>& owned_groups,
	    const std::function<bool(const std::string&)>& revoke);
	~MysqlDao();

private:
	MysqlDao(); //建立连接池；只由 Singleton 调用
	//MySQL连接池对象, 用于管理MySQL连接, 提供线程安全的获取和归还连接的接口
	//连接池在首次 GetInstance 时建立，进程退出时关闭
	std::unique_ptr<MysqlPool> pool_;
};

struct UserInfo {
	int uid; //用户ID
	std::string name; //用户名
	std::string email; //邮箱
	std::string pwd; //密码
};
