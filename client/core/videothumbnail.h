#ifndef VIDEOTHUMBNAIL_H
#define VIDEOTHUMBNAIL_H

#include <QImage>
#include <QMediaPlayer>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVideoSink>

//取视频第一帧作为聊天预览
//QMediaPlayer 异步加载本地视频，QVideoSink 收到第一帧后转换成 QImage 返回；
//解码失败、没有视频轨或超时都发 failed，由调用方退回通用视频卡片。

//取到首个可用视频帧或失败后通知调用方，图片生成不阻塞界面线程。

class VideoThumbnailer : public QObject
{
    Q_OBJECT

public:
    explicit VideoThumbnailer(QObject *parent = nullptr);

    void grab(const QString &path); //开始取首帧，结果通过信号返回

signals:
    void finished(const QImage &image); //返回的图像已经可以供调用方生成预览。
    void failed(); //解码失败、没有首帧或等待超时，停止此次请求。

private:
    void finishWith(const QImage &image); //先结束播放器和定时器，再通知使用者。
    void fail(); //统一结束无法取到画面的路径。

    QMediaPlayer _player; //加载目标视频并驱动解码。
    QVideoSink _sink; //接收解码得到的图像。
    QTimer _timeout; //限制等待首帧的时间，避免任务一直占住页面。
    bool _active = false; //本轮取帧请求仍能接受结果。
};

#endif // VIDEOTHUMBNAIL_H
