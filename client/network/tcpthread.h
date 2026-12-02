#ifndef TCPTHREAD_H
#define TCPTHREAD_H

#include <QThread>

//RAII线程封装：构造时创建线程并把TcpMgr移入，析构时停连接、退线程
class TcpThread
{
public:
    TcpThread(); //创建线程并迁移TcpMgr
    ~TcpThread(); //关连接、迁回主线程、join
    TcpThread(const TcpThread &) = delete;
    TcpThread &operator=(const TcpThread &) = delete;

private:
    QThread *_thread = nullptr; //由本实例持有。收发结束并等待线程退出后释放。
};

#endif // TCPTHREAD_H
