#ifndef SINGLETON_H
#define SINGLETON_H

#include <memory>
#include <mutex>
//单例的模板类

//客户端单例由受控的应用退出顺序释放。QObject 单例要在 QApplication 还存在时 Destroy。

template <typename T> class Singleton
{
protected:
    Singleton() = default; //子类继承时可以构造基类
    Singleton(const Singleton<T> &) = delete; //禁止拷贝构造和赋值操作
    Singleton &operator=(const Singleton<T> &st) = delete;
    static std::shared_ptr<T> _instance; //单例类的唯一实例

public:
    //返回单例实例的静态方法
    static std::shared_ptr<T> GetInstance()
    {
        static std::once_flag s_flag; //保证只执行一次的标志
        std::call_once(s_flag, [&]() {
            _instance = std::shared_ptr<T>(new T); //创建单例实例
        });
        return _instance;
    }

    //退出时在 QGuiApplication 销毁前释放 QObject 单例：
    //静态 shared_ptr 的析构发生在 main 返回之后，那时 Qt 应用对象已经不存在
    //释放实例名。
    //释放实例名。
    static void Destroy() { _instance.reset(); }

    ~Singleton() = default;
};

template <typename T> std::shared_ptr<T> Singleton<T>::_instance = nullptr; //初始化静态成员变量

#endif // SINGLETON_H
