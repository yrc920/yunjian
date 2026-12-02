#ifndef MESSAGETEXT_H
#define MESSAGETEXT_H

#include <QColor>
#include <QObject>
#include <QQuickTextDocument>
#include <QString>
#include <QtQml/qqmlregistration.h>
#include <QVariant>
#include <QVariantList>

//表情在文档中占用宽度，图片由气泡覆盖层绘制。
//占位高度固定为 1px，让消息行高由正文字体决定。

//把一段消息正文写进 Qt 文档，并提供表情覆盖层需要的位置与行盒。聊天业务不用直接操作 QTextDocument。

class MessageText : public QObject
{
    Q_OBJECT
    QML_ELEMENT

public:
    explicit MessageText(QObject *parent = nullptr);

    //接收表情目录 {token, file}，返回覆盖层绘制所需的 {pos, url}。
    Q_INVOKABLE QVariantList apply(QQuickTextDocument *document, const QString &text,
        const QColor &color, int pixelSize, int emojiSize, const QVariantList &tokens);

    //返回 TextEdit 内容坐标中的行顶和行高，纯表情行也能据此居中。
    Q_INVOKABLE QVariantMap lineMetrics(QQuickTextDocument *document, int position) const;
};

#endif // MESSAGETEXT_H
