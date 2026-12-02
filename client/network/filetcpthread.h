#ifndef FILETCPTHREAD_H
#define FILETCPTHREAD_H

#include <QThread>

//资源网络线程：与聊天TcpMgr分开，避免大文件分片阻塞聊天收发
class FileTcpThread
{
public:
    FileTcpThread(); //创建资源网络线程并迁移FileTcpMgr
    ~FileTcpThread(); //关连接、迁回主线程、join
    FileTcpThread(const FileTcpThread &) = delete;
    FileTcpThread &operator=(const FileTcpThread &) = delete;

private:
    QThread *_thread = nullptr; //文件连接专用事件循环，由析构函数等待退出并释放。
};

#endif // FILETCPTHREAD_H
