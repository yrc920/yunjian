#pragma once

#include "protocol/Protocol.h"

#include <atomic>
#include <QSet>
#include <QString>

//一次在途的头像/文件上传：窗口里的分片已发出，等待服务器逐片确认
struct UploadFileInfo {
    QString _upload_key;
    QString _md5;
    QString _name;
    QString _path;
    qint64 _total_size = 0;
    qint64 _trans_size = 0; //连续确认到的字节数，界面进度用它
    int _seq = 0; //已经发出的最大分片序号
    int _max_seq = 0; //总分片数
    int _confirmed_seq = 0; //连续确认到的分片序号
    QSet<int> _flighting; //已发送、未确认
    QSet<int> _acked; //已确认、但还没连成连续段
    int _uid = 0;
    ReqId _req_id = ID_UPLOAD_HEAD_ICON_REQ;
    std::atomic<bool> _paused{false}; //视频/文件可以单独暂停，网络线程按它决定是否继续发片
    //聊天图片/视频/文件上传完成后回写消息状态用；头像与普通文件为0
    qint64 _chat_msg_id = 0;
    int _touid = 0;
    qint64 _thread_id = 0;
    int _thread_type = 1; //1 单聊 / 2 群聊：资源服务器按它决定完成通知发给谁
    QString _unique_id;
};

//一次断点下载：seq 从 1 开始，写完后由 FileTcpMgr 继续请求下一片
struct DownloadFileInfo {
    QString _name;
    QString _request_key;
    qint64 _message_id = 0;
    QString _client_path;
    int _owner_uid = 0;
    int _seq = 1;
    qint64 _total_size = 0;
    qint64 _current_size = 0;
    std::atomic<bool> _paused{false}; //暂停后不再请求下一片，继续时从当前偏移续传
};
