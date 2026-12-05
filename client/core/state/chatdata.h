#pragma once

#include "protocol/Protocol.h"

#include <memory>
#include <QHash>
#include <QJsonArray>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <vector>

//消息对象随会话窗口读写。服务端编号支持定位和排序，客户端编号用于匹配在途发送和重试。

class QJsonArray;

//消息状态：只影响自己发的消息，对方消息不显示状态图标
enum class ChatMessageStatus : int {
    Sending = 0,
    Sent = 1,
    Failed = 2,
    Unread = 3,
    Read = 4,
};

//一次聊天操作的会话上下文。thread_id 是唯一标识，群聊没有"对方 uid"
struct ConversationRef {
    qint64 _thread_id = 0;
    ThreadType _kind = ThreadType::Private;
    int _peer_uid = 0;

    bool IsGroup() const { return _kind == ThreadType::Group; }
    //会话已经取得服务端编号时，才可按会话号发送或同步。
    bool Valid() const { return _thread_id > 0; }
};

//图片/视频/文件在界面上的传输状态：图片只用到进度，视频与文件还要按状态显示按钮
enum class ResourceTransferState : int {
    None = 0, //接收方还没开始下载
    Preparing = 1, //视频在准备首帧、消息等待落库
    Uploading = 2,
    UploadPaused = 3,
    Downloading = 4,
    DownloadPaused = 5,
    Done = 6,
    Failed = 7,
    WaitingUpload = 8,
};

struct TextChatData {
    TextChatData(QString msg_id, QString msg_content, int fromuid, int touid, qint64 message_id = 0,
        qint64 thread_id = 0, ChatMessageStatus status = ChatMessageStatus::Sending)
        : _msg_id(msg_id), _msg_content(msg_content), _from_uid(fromuid), _to_uid(touid),
          _message_id(message_id), _thread_id(thread_id), _status(status)
    {
    }
    QString _msg_id;
    qint64 _message_id = 0;
    qint64 _thread_id = 0;
    ChatMessageStatus _status = ChatMessageStatus::Sending;
    QString _msg_content;
    QString _imageSource; //图片消息的本地显示地址（data/file URL），始终指向缩略图
    int _imageWidth = 0;
    int _imageHeight = 0;
    int _transferProgress = -1; //图片/视频/文件的传输进度 0..100，-1 表示不显示进度条
    ChatMsgType _msg_type = ChatMsgType::Text; //消息类型，历史同步与发送时确定
    QString _resource_name; //图片/视频/文件在资源服务器上的名字，文本为空
    QString _resource_md5; //资源内容的 md5，上传重试时直接复用
    bool _resource_ready = true;
    QString _file_name; //文件/视频的原始显示名
    qint64 _file_size = 0; //文件/视频的字节数
    QString _thumb_name; //视频首帧资源名，接收方先下载它做预览
    QString _local_path; //完整资源在本机的位置，点开查看器/另存为时使用
    ResourceTransferState _transfer_state = ResourceTransferState::None;
    //群消息 @ 到的成员 uid；自己的 uid 在里面时气泡高亮，会话行显示"有人@我"
    QStringList _mentions;
    int _from_uid;
    int _to_uid;
    qint64 _time = 0; //入库时间使用 UNIX 秒。尚无入库时间时取 0。
    bool _recalled = false; //已撤回：正文已清空，界面只显示一行提示，不再显示气泡
    //自己撤回时本地保留原文，供「重新编辑」填回输入框；服务端那份已经清空
    QString _recalled_text;

    bool IsAttachment() const
    {
        return _msg_type == ChatMsgType::Image || _msg_type == ChatMsgType::Video ||
               _msg_type == ChatMsgType::File;
    }
};

struct TextChatMsg {
    TextChatMsg(int fromuid, int touid, const QJsonArray &arrays, qint64 thread_id = 0,
        int thread_type = static_cast<int>(ThreadType::Private));
    int _to_uid;
    int _from_uid;
    qint64 _thread_id = 0;
    int _thread_type = static_cast<int>(ThreadType::Private);
    std::vector<std::shared_ptr<TextChatData>> _chat_msgs;
};

//本机会话的展示状态。数值对应 SQLite thread.hidden。
enum class ThreadVisibility {
    Visible = 0, //显示在会话列表。
    Removed = 1, //删除会话后从列表和会话搜索移除。
    Hidden = 2, //从列表隐藏，仍可搜索和打开。
};

//一个聊天会话：thread_id 来自服务端，_chat_msgs 始终按 message_id 排序
struct ChatThreadData {
    explicit ChatThreadData(qint64 thread_id = 0) : _thread_id(thread_id) {}

    //按 msgid 去重合并：同一条消息可能先以「发送中」进入列表，
    //回执或历史同步再带服务端 message_id 回来，这里只做原地更新并重新排序
    void AppendMsgs(const std::vector<std::shared_ptr<TextChatData>> &msgs);
    void AppendSendingMedia(); //回到最新一页时，一并显示仍在发送的附件。
    //回包先查在途附件，再查当前窗口。翻到旧消息时，附件仍能继续发送。
    std::shared_ptr<TextChatData> FindByClientId(int sender, const QString &id) const;

    qint64 _thread_id = 0;
    std::vector<std::shared_ptr<TextChatData>> _chat_msgs;
    QHash<QString, std::shared_ptr<TextChatData>> _sending_media; //按客户端编号保留在途附件。
    //会话在本机的整理状态：置顶、单聊免打扰和列表可见性。
    //群免打扰从群资料读取。
    bool _pinned = false;
    bool _muted = false;
    ThreadVisibility _visibility = ThreadVisibility::Visible; //本机列表与会话搜索的可见性。
    qint64 _latest_snapshot_id = 0; //会话快照中已见到的最大消息号，正文可能仍在同步。
    qint64 _hidden_after_id = 0; //隐藏前已知的消息号，补回比它新的对端消息时恢复显示。
    std::shared_ptr<TextChatData> _later_preview; //搜索窗口尚未读到最新时，会话预览仍跟随最新一条
    std::shared_ptr<TextChatData> LatestMessage() const
    {
        //根据当前数据是否可用，选择实际值或默认结果。
        return _later_preview ? _later_preview : (_chat_msgs.empty() ? nullptr : _chat_msgs.back());
    }
    qint64 _peer_read_id = 0; //对端已读游标，处理先到的已读通知与后到的发送回执
    qint64 _first_unread_id = 0;
    qint64 _draft_activity = 0;
    QString _draft_preview; //草稿纯文本，会话列表用它替代最后一条消息
};

//系统消息用服务端号。普通消息按发送者和客户端号匹配待发送气泡。
QString MessageKey(const std::shared_ptr<TextChatData> &message);

Q_DECLARE_METATYPE(std::shared_ptr<TextChatMsg>)
