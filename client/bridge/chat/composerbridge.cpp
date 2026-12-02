#include "composerbridge.h"

#include "core/state/usermgr.h"

#include <QBuffer>
#include <QByteArray>
#include <QClipboard>
#include <QColor>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QIODevice>
#include <QMetaObject>
#include <QMimeData>
#include <QObject>
#include <QPainter>
#include <QPointer>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTextFragment>
#include <QTextImageFormat>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <QVariant>

//输入文档先记录能显示的内容；压缩图、原始附件和当前会话草稿分别保存，切换页面时按会话归还。

namespace {
constexpr int UploadMaxSide = 1600; //上传压缩图的长边上限，点开大图时不至于模糊
constexpr int ThumbMaxWidth = 480; //气泡缩略图按 2x 屏幕准备，实际显示再缩到 220 宽
constexpr int ThumbMaxHeight = 360;
constexpr int PreviewMaxWidth = 160; //输入区里的显示尺寸，与图片像素尺寸分开
constexpr int PreviewMaxHeight = 100;
constexpr int ImageQuality = 86;
//表情图片的唯一格式号：Qt 会把相邻且格式完全相同的图片并成一个 fragment，
//TextEdit 只画这个 fragment 的第一张，连打两个同款表情就会少一个
constexpr int EmojiSerialProperty = QTextFormat::UserProperty + 40;

//带透明像素的图必须存 PNG，否则透明区域会变黑；不透明照片一律 JPEG，体积小很多
bool hasTransparency(const QImage &image)
{
    //没有透明通道可直接判定为不透明；有通道时检查像素的 alpha。
    if (!image.hasAlphaChannel())
        return false;
    const QImage argb = image.convertToFormat(QImage::Format_ARGB32);
    for (int y = 0; y < argb.height(); ++y) {
        const auto *line = reinterpret_cast<const QRgb *>(argb.constScanLine(y));
        for (int x = 0; x < argb.width(); ++x) {
            if (qAlpha(line[x]) < 255)
                return true;
        }
    }
    return false;
}

//按长边等比缩放；图片本身更小时不放大，避免把缩略图再糊一层
QImage shrinkTo(const QImage &image, int max_width, int max_height)
{
    //原图已经在上限内就直接复用，超过时等比缩小。
    if (image.width() <= max_width && image.height() <= max_height)
        return image;
    return image.scaled(max_width, max_height, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

QByteArray encodeImage(const QImage &image, QByteArray *format)
{
    QByteArray bytes; //用 QBuffer 接收编码结果，不为这一步额外创建磁盘文件。
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::WriteOnly))
        return {};
    if (hasTransparency(image)) {
        if (format)
            *format = "png";
        return image.save(&buffer, "PNG") ? bytes : QByteArray();
    }
    if (format)
        *format = "jpg";
    return image.save(&buffer, "JPG", ImageQuality) ? bytes : QByteArray();
}

const QString pendingPrefix = QStringLiteral("yunjian-pending-image:");

QImage pendingImage()
{
    //先绘制写入文档的占位图，真正的缩略图完成后再替换。
    QImage image(132, 32, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QColor(100, 110, 130));
    painter.setBrush(QColor(128, 128, 128, 28));
    painter.drawRoundedRect(QRectF(1, 1, 130, 30), 7, 7);
    painter.drawText(image.rect(), Qt::AlignCenter, QStringLiteral("正在处理图片…"));
    return image;
}

bool replacePendingImage(
    QTextDocument &doc, const QString &marker, const QString &source, const QSize &pixels)
{
    for (auto block = doc.begin(); block.isValid(); block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const auto fragment = it.fragment();
            if (!fragment.isValid() || !fragment.charFormat().isImageFormat() ||
                fragment.charFormat().toImageFormat().name() != marker)
                continue;
            QTextCursor cursor(&doc);
            cursor.setPosition(fragment.position()); //把文本光标移到指定位置。
            cursor.setPosition(fragment.position() + 1, QTextCursor::KeepAnchor); //把文本光标移到指定位置。
            if (source.isEmpty()) {
                cursor.removeSelectedText();
            } else {
                QTextImageFormat format;
                format.setName(source);
                const auto display =
                    pixels.scaled(PreviewMaxWidth, PreviewMaxHeight, Qt::KeepAspectRatio);
                format.setWidth(display.width());
                format.setHeight(display.height());
                cursor.insertImage(format); //在文档当前位置插入图片。
            }
            return true;
        }
    }
    return false;
}

}

ComposerBridge::ComposerBridge(QObject *parent) : QObject(parent)
{
    _imagePool.setMaxThreadCount(1);
    _draftTimer.setSingleShot(true); //草稿防抖：连续输入时只在停下后写一次库
    _draftTimer.setInterval(600);
    connect(&_draftTimer, &QTimer::timeout, this, &ComposerBridge::saveDraft);
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this] {
        if (_draftTimer.isActive())
            saveDraft();
    });
    connect(UserMgr::GetInstance().get(), &UserMgr::SessionCleared, this, [this] {
        if (_draftTimer.isActive()) {
            saveDraft();
            _draftTimer.stop();
        }
        if (_document)
            disconnect(_document, &QTextDocument::contentsChanged, this, nullptr);
        _document = nullptr;
        _draftKey = 0; //重置草稿。
        _drafts.clear(); //清空草稿。
        _imageJobs.clear(); //清空图片占位。
        _imagePool.clear();
        emit preparingImagesChanged();
        _images.clear();
        _mentions.clear(); //清空提及信息。
        _attachments.clear();
        emit attachmentsChanged();
    });

    //设置里清空历史时草稿也一起没了：内存缓存与当前文档都要清，否则切回去又冒出来
    connect(UserMgr::GetInstance().get(), &UserMgr::DraftsCleared, this, [this](qint64 threadId) {
        for (auto it = _imageJobs.begin(); it != _imageJobs.end();) {
            if (threadId == 0 || it.value() == threadId)
                it = _imageJobs.erase(it);
            else
                ++it;
        }
        emit preparingImagesChanged();
        if (threadId == 0) {
            _drafts.clear(); //清空草稿。
            if (!_attachments.isEmpty()) {
                _attachments.clear();
                emit attachmentsChanged();
            }
            if (_document) {
                const QSignalBlocker blocker(_document);
                _document->clear();
            }
            return;
        }
        _drafts.remove(threadId); //按键移除草稿。
        if (threadId == _draftKey) {
            if (!_attachments.isEmpty()) {
                _attachments.clear();
                emit attachmentsChanged();
            }
            if (_document) {
                const QSignalBlocker blocker(_document);
                _document->clear();
            }
        }
    });
}

ComposerBridge::~ComposerBridge()
{
    if (_draftTimer.isActive())
        saveDraft();
    _imagePool.clear();
}

bool ComposerBridge::preparingImages() const
{
    return _imageJobs.values().contains(_draftKey);
}

void ComposerBridge::saveDraft()
{
    if (_draftKey == 0 || !_document)
        return;
    QVariantMap mentions;
    for (auto it = _mentions.cbegin(); it != _mentions.cend(); ++it)
        mentions.insert(it.key(), it.value()); //登记到提及信息。
    QVariantMap images;
    for (auto block = _document->begin(); block.isValid(); block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const auto fragment = it.fragment();
            if (!fragment.isValid() || !fragment.charFormat().isImageFormat())
                continue;
            const auto key = imageKey(fragment.charFormat().toImageFormat().name());
            const auto image = _images.constFind(key);
            if (image != _images.cend()) {
                images.insert(key,
                    QVariantMap{{"path", image->uploadPath}, {"width", image->pixelSize.width()},
                        {"height", image->pixelSize.height()}});
            }
        }
    }
    const QVariantMap draft{{"html", _document->isEmpty() ? QString() : _document->toHtml()},
        {"attachments", _attachments}, {"mentions", mentions}, {"images", images}};
    storeDraft(_draftKey, draft);
}

void ComposerBridge::storeDraft(qint64 key, const QVariantMap &draft)
{
    if (key < 0)
        _drafts.insert(key, draft); //登记到草稿。
    else
        UserMgr::GetInstance()->SetThreadDraft(key, draft);
}

//发送成功：停掉防抖定时器并立即把草稿置空，列表预览马上回到最后一条消息
void ComposerBridge::clearDraft()
{
    _draftTimer.stop();
    _drafts.remove(_draftKey); //按键移除草稿。
    _mentions.clear(); //清空提及信息。
    _images.clear();
    if (_draftKey > 0)
        UserMgr::GetInstance()->SetThreadDraft(_draftKey, {});
}

void ComposerBridge::refreshInlineContent()
{
    bool has = false;
    if (_document) {
        for (QTextBlock block = _document->begin(); block.isValid() && !has; block = block.next()) {
            for (auto it = block.begin(); !it.atEnd(); ++it) {
                const QTextFragment fragment = it.fragment();
                if (fragment.isValid() && fragment.charFormat().isImageFormat()) {
                    has = true;
                    break;
                }
            }
        }
    }
    if (has == _hasInlineContent)
        return;
    _hasInlineContent = has;
    emit inlineContentChanged(); //让输入区重新判断是否可发送。
}

void ComposerBridge::setError(const QString &message)
{
    _errorText = message;
    emit errorTextChanged(); //显示最新的错误提示。
}

QString ComposerBridge::imageKey(const QString &source)
{
    return QString::fromLatin1(
        QCryptographicHash::hash(source.toUtf8(), QCryptographicHash::Sha1).toHex());
}

int ComposerBridge::insertImage(QQuickTextDocument *document, int position, const QUrl &url)
{
    //首先限制来源为本机文件，失败时让调用方保持原光标。
    if (!url.isLocalFile()) {
        setError(tr("请拖入本地图片文件"));
        return position;
    }
    return prepareImage(document, position, url.toLocalFile(), {});
}

int ComposerBridge::prepareImage(
    QQuickTextDocument *document, int position, const QString &file, const QImage &image)
{
    if (!document || !document->textDocument() || _draftKey == 0)
        return position;
    if (_imageJobs.size() >= 12) {
        setError(tr("正在处理多张图片，请稍候"));
        return position;
    }
    const auto directory = UserMgr::PendingImageDir();
    if (directory.isEmpty())
        return position;
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto marker = pendingPrefix + id;
    _imageJobs.insert(marker, _draftKey); //登记到图片占位。
    emit preparingImagesChanged();
    setError({});

    auto *doc = document->textDocument();
    doc->addResource(QTextDocument::ImageResource, QUrl(marker), pendingImage());
    QTextImageFormat format;
    format.setName(marker);
    format.setWidth(132);
    format.setHeight(32);
    QTextCursor cursor(doc);
    cursor.setPosition(qBound(0, position, doc->characterCount() - 1)); //把文本光标移到指定位置。
    cursor.insertImage(format); //在文档当前位置插入图片。

    const QPointer<ComposerBridge> self(this);
    _imagePool.start([self, marker, id, directory, file, image] {
        QImage input = image;
        if (!file.isEmpty()) {
            QImageReader reader(file);
            reader.setAutoTransform(true);
            const auto size = reader.size();
            if (size.width() > UploadMaxSide || size.height() > UploadMaxSide)
                reader.setScaledSize(
                    size.scaled(UploadMaxSide, UploadMaxSide, Qt::KeepAspectRatio));
            input = reader.read();
        }

        QString source;
        QString path;
        QString error;
        QSize pixels;
        if (input.isNull()) {
            error = tr("无法读取图片");
        } else {
            const QImage upload = shrinkTo(input, UploadMaxSide, UploadMaxSide);
            QByteArray suffix;
            const auto bytes = encodeImage(upload, &suffix);
            const auto thumb = shrinkTo(upload, ThumbMaxWidth, ThumbMaxHeight);
            QByteArray thumbSuffix;
            const auto thumbnail = encodeImage(thumb, &thumbSuffix);
            if (bytes.isEmpty() || thumbnail.isEmpty()) {
                error = tr("图片压缩失败");
            } else {
                const QString mime =
                    thumbSuffix == "png" ? QStringLiteral("png") : QStringLiteral("jpeg");
                source = QStringLiteral("data:image/%1;base64,%2")
                             .arg(mime, QString::fromLatin1(thumbnail.toBase64()));
                pixels = thumb.size();
                path =
                    QDir(directory).filePath(id + QLatin1Char('.') + QString::fromLatin1(suffix));
                QSaveFile output(path);
                //先建好保存目录，之后才能创建目标文件。
                if (!QDir().mkpath(directory) || !output.open(QIODevice::WriteOnly) ||
                    output.write(bytes) != bytes.size() || !output.commit()) {
                    error = tr("无法保存待发送图片");
                    path.clear(); //清空本机文件路径。
                    source.clear();
                }
            }
        }
        QMetaObject::invokeMethod(
            qApp,
            [self, marker, source, path, pixels, error] {
                if (self)
                    self->completeImage(marker, source, path, pixels, error);
                else if (!path.isEmpty())
                    QFile::remove(path);
            },
            Qt::QueuedConnection);
    });
    return cursor.position();
}

void ComposerBridge::completeImage(const QString &marker, const QString &source,
    const QString &uploadPath, const QSize &pixels, const QString &error)
{
    const auto key = _imageJobs.take(marker);
    emit preparingImagesChanged();
    bool replaced = false;
    if (key == _draftKey && key != 0 && _document) {
        replaced = replacePendingImage(*_document, marker, source, pixels);
        if (replaced && !source.isEmpty())
            _images.insert(imageKey(source), InsertedImage{uploadPath, pixels});
        if (replaced && !error.isEmpty())
            setError(error);
        if (replaced)
            saveDraft();
    } else if (key != 0) {
        auto draft = key < 0 ? _drafts.value(key) : UserMgr::GetInstance()->ThreadDraft(key);
        QTextDocument doc;
        doc.setHtml(draft.value("html").toString()); //从富文本恢复可显示的文档。
        replaced = replacePendingImage(doc, marker, source, pixels);
        if (replaced) {
            draft.insert("html", doc.isEmpty() ? QString() : doc.toHtml()); //登记到草稿。
            if (!source.isEmpty()) {
                auto images = draft.value("images").toMap();
                images.insert(
                    imageKey(source), QVariantMap{{"path", uploadPath}, {"width", pixels.width()},
                                          {"height", pixels.height()}});
                draft.insert("images", images); //登记到草稿。
            }
            storeDraft(key, draft);
        }
    }
    if (!replaced && !uploadPath.isEmpty())
        QFile::remove(uploadPath);
}

//拖入/粘贴时按扩展名分流；只接受真实存在的本地文件，目录和空文件直接忽略
QString ComposerBridge::fileKind(const QUrl &url) const
{
    //文件类型判断只对本机 URL 有效。
    if (!url.isLocalFile())
        return {};
    const QFileInfo info(url.toLocalFile());
    if (!info.isFile() || info.size() <= 0)
        return {};

    static const QStringList images = {QStringLiteral("png"), QStringLiteral("jpg"),
        QStringLiteral("jpeg"), QStringLiteral("bmp"), QStringLiteral("webp")};
    static const QStringList videos = {QStringLiteral("mp4"), QStringLiteral("mov"),
        QStringLiteral("mkv"), QStringLiteral("avi"), QStringLiteral("webm")};
    const QString suffix = info.suffix().toLower();
    if (images.contains(suffix))
        return QStringLiteral("image");
    if (videos.contains(suffix))
        return QStringLiteral("video");
    return QStringLiteral("file");
}

QVariantList ComposerBridge::clipboardFiles() const
{
    QVariantList result;
    const QMimeData *mime = QGuiApplication::clipboard()->mimeData();
    if (!mime || !mime->hasUrls())
        return result;
    for (const QUrl &url : mime->urls()) {
        const QString kind = fileKind(url);
        if (kind.isEmpty())
            continue;
        //追加到响应。
        result.append(
            QVariantMap{{QStringLiteral("url"), url.toString()}, {QStringLiteral("kind"), kind}});
    }
    return result;
}

int ComposerBridge::paste(QQuickTextDocument *document, int position, int selectionEnd)
{
    if (!document || !document->textDocument())
        return position;
    const QMimeData *mime = QGuiApplication::clipboard()->mimeData();
    if (!mime)
        return position;
    QTextCursor cursor(document->textDocument());
    const int end = document->textDocument()->characterCount() - 1;
    cursor.setPosition(qBound(0, position, end)); //把文本光标移到指定位置。
    cursor.setPosition(qBound(0, selectionEnd, end), QTextCursor::KeepAnchor); //把文本光标移到指定位置。
    cursor.removeSelectedText();
    position = cursor.position();
    if (mime->hasUrls()) {
        for (const QUrl &url : mime->urls())
            position = insertImage(document, position, url);
        return position;
    }
    //从气泡或输入框复制出来的富文本可能带内置表情：按片段还原，
    //否则纯文本里只剩一个对象替换符，粘进来是个空白
    if (mime->hasHtml() && mime->html().contains(QStringLiteral("qrc:/res/emoji/"))) {
        cursor.insertFragment(QTextDocumentFragment::fromHtml(mime->html()));
        position = cursor.position();
        normalizeEmoji(document); //粘贴过来的相邻同款表情同样要拆开
        return position;
    }
    if (mime->hasImage())
        return prepareImage(document, position, {}, qvariant_cast<QImage>(mime->imageData()));
    cursor.insertText(mime->text()); //在当前编辑位置插入文字。
    return cursor.position();
}

QVariantList ComposerBridge::parts(QQuickTextDocument *document) const
{
    QVariantList result;
    if (preparingImages() || !document || !document->textDocument())
        return result;
    QString text;
    const auto flush = [&](int end) {
        if (text.isEmpty())
            return;
        //@ 只在正文里还留着"@名字"时才算数：用户删掉名字后不该继续提醒对方
        QStringList mentions;
        for (auto it = _mentions.cbegin(); it != _mentions.cend(); ++it) {
            if (text.contains(QLatin1Char('@') + it.key()))
                mentions.append(QString::number(it.value())); //追加到提及信息。
        }
        //追加到响应。
        result.append(
            QVariantMap{{"kind", "text"}, {"text", text}, {"mentions", mentions}, {"end", end}});
        text.clear(); //清空消息正文。
    };
    for (QTextBlock block = document->textDocument()->begin(); block.isValid();
        block = block.next()) {
        if (block != document->textDocument()->begin())
            text += QLatin1Char('\n');
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment fragment = it.fragment();
            if (!fragment.isValid())
                continue;
            if (fragment.charFormat().isImageFormat()) {
                const auto format = fragment.charFormat().toImageFormat();
                const QString source = format.name();
                if (source.startsWith(pendingPrefix))
                    continue;
                //内置表情：把图片还原成 token 并留在同一段文本里，不要拆成图片附件
                const QString emoji = format.property(QTextFormat::ImageAltText).toString();
                if (source.startsWith(QStringLiteral("qrc:/res/emoji/")) && !emoji.isEmpty()) {
                    for (int i = 0; i < fragment.length(); ++i)
                        text += emoji;
                    continue;
                }
                flush(fragment.position());
                const auto inserted = _images.constFind(imageKey(source));
                const QSize pixel = inserted != _images.constEnd()
                                        ? inserted->pixelSize
                                        : QSize(qRound(format.width()), qRound(format.height()));
                //一个 fragment 可能包含多个相同图片对象，每个都要带上自己的上传文件
                for (int i = 0; i < fragment.length(); ++i) {
                    //追加到响应。
                    result.append(QVariantMap{
                        {"kind", "image"},
                        {"source", source},
                        {"upload",
                            inserted != _images.constEnd() ? inserted->uploadPath : QString()},
                        {"width", pixel.width()},
                        {"height", pixel.height()},
                        {"end", fragment.position() + i + 1},
                    });
                }
            } else {
                text += fragment.text();
            }
        }
    }
    flush(document->textDocument()->characterCount() - 1);
    //附件排在文字/图片之后，按添加顺序逐个发送
    for (const QVariant &attachment : _attachments)
        result.append(attachment); //追加到响应。
    return result;
}

void ComposerBridge::consumeSent(const QVariantList &parts, int count)
{
    int textEnd = 0;
    int attachments = 0;
    for (int i = 0; i < count && i < parts.size(); ++i) {
        const auto item = parts.at(i).toMap();
        if (item.contains("end"))
            textEnd = item.value("end").toInt();
        else
            ++attachments;
    }
    if (_document && textEnd > 0) {
        QTextCursor cursor(_document);
        //把文本光标移到指定位置。
        cursor.setPosition(qMin(textEnd, _document->characterCount() - 1), QTextCursor::KeepAnchor);
        cursor.removeSelectedText();
    }
    if (attachments > 0) {
        _attachments.remove(0, qMin(qsizetype(attachments), _attachments.size()));
        emit attachmentsChanged();
    }
    _draftTimer.stop();
    saveDraft();
}

//选择/拖入视频或文件后追加一条附件记录；同一路径只保留一次
bool ComposerBridge::addAttachment(const QUrl &url, const QString &kind)
{
    if (kind != "video" && kind != "file") {
        setError(tr("不支持的附件类型"));
        return false;
    }
    if (!url.isLocalFile()) {
        setError(tr("请选择本地文件"));
        return false;
    }
    const QFileInfo info(url.toLocalFile());
    if (!info.isFile() || info.size() <= 0) {
        setError(tr("文件不存在或为空"));
        return false;
    }

    const QString path = info.absoluteFilePath();
    for (const QVariant &item : _attachments) {
        if (item.toMap().value("path").toString() == path)
            return true; //重复拖同一个文件不叠加卡片
    }
    if (_attachments.size() >= 20) {
        setError(tr("一次最多添加 20 个附件"));
        return false;
    }
    _attachments.append(QVariantMap{
        {"kind", kind},
        {"path", path},
        {"name", info.fileName()},
        {"size", info.size()},
    });
    setError({});
    _draftTimer.start();
    emit attachmentsChanged();
    return true;
}

void ComposerBridge::removeAttachment(int index)
{
    if (index < 0 || index >= _attachments.size())
        return;
    _attachments.removeAt(index);
    _draftTimer.start();
    emit attachmentsChanged();
}

void ComposerBridge::clearAttachments()
{
    //发送成功或用户主动清空时，当前会话的暂存也一起删掉
    if (_attachments.isEmpty())
        return;
    _attachments.clear();
    _draftTimer.start();
    emit attachmentsChanged();
}

void ComposerBridge::switchConversation(QQuickTextDocument *document, qint64 threadId, int peerUid)
{
    const qint64 pendingKey = -qint64(peerUid);
    const qint64 key = threadId > 0 ? threadId : pendingKey;
    if (!document || !document->textDocument() || key == _draftKey)
        return;
    if (threadId > 0 && pendingKey < 0) {
        for (auto it = _imageJobs.begin(); it != _imageJobs.end(); ++it) {
            if (it.value() == pendingKey)
                it.value() = threadId;
        }
    }
    //建会话回包到达时保留正在编辑的文档和光标。
    if (threadId > 0 && peerUid > 0 && _draftKey == pendingKey) {
        _draftKey = threadId;
        emit preparingImagesChanged();
        _drafts.remove(pendingKey); //按键移除草稿。
        saveDraft();
        return;
    }

    auto *doc = document->textDocument();
    if (_draftTimer.isActive()) {
        saveDraft();
        _draftTimer.stop();
    }
    QVariantMap draft;
    if (threadId > 0 && _drafts.contains(pendingKey)) {
        draft = _drafts.take(pendingKey);
        UserMgr::GetInstance()->SetThreadDraft(threadId, draft);
    } else if (threadId > 0) {
        draft = UserMgr::GetInstance()->ThreadDraft(threadId); //取出本次处理用的草稿。
    } else {
        draft = _drafts.value(key);
    }
    _draftKey = key;
    emit preparingImagesChanged();
    _mentions.clear(); //清空提及信息。
    _images.clear();
    const auto mentions = draft.value("mentions").toMap();
    for (auto it = mentions.cbegin(); it != mentions.cend(); ++it)
        _mentions.insert(it.key(), it.value().toInt()); //登记到提及信息。
    const auto images = draft.value("images").toMap();
    for (auto it = images.cbegin(); it != images.cend(); ++it) {
        const auto image = it.value().toMap();
        _images.insert(
            it.key(), InsertedImage{image.value("path").toString(),
                          QSize(image.value("width").toInt(), image.value("height").toInt())});
    }
    {
        const QSignalBlocker blocker(doc);
        const QString html = draft.value("html").toString();
        doc->setHtml(html); //从富文本恢复可显示的文档。
        QStringList interruptions;
        for (auto block = doc->begin(); block.isValid(); block = block.next()) {
            for (auto it = block.begin(); !it.atEnd(); ++it) {
                const auto fragment = it.fragment();
                if (!fragment.isValid() || !fragment.charFormat().isImageFormat())
                    continue;
                const auto marker = fragment.charFormat().toImageFormat().name();
                if (marker.startsWith(pendingPrefix)) {
                    if (_imageJobs.contains(marker))
                        doc->addResource(
                            QTextDocument::ImageResource, QUrl(marker), pendingImage());
                    else
                        interruptions.append(marker);
                }
            }
        }
        for (const auto &marker : interruptions)
            replacePendingImage(*doc, marker, {}, {});
    }
    if (_document != doc) {
        if (_document)
            disconnect(_document, &QTextDocument::contentsChanged, this, nullptr);
        _document = doc;
        connect(doc, &QTextDocument::contentsChanged, this, [this] {
            _draftTimer.start();
            refreshInlineContent();
        });
    }
    normalizeEmoji(document); //草稿里的连续同款表情要重新拆开
    refreshInlineContent();
    //把这个会话上次留下的附件换回来；没有就是空列表
    _attachments = draft.value("attachments").toList();
    emit attachmentsChanged();
    setError({});
}

//在光标处插入 "@名字 "：只改文档，光标位置由 QML 按插入长度前移。
//名字里不能带换行，否则会把一条消息拆成多行
//内置表情插成图片：输入框所见即所得，发送时 parts() 再还原成 token 文本
int ComposerBridge::insertEmoji(QQuickTextDocument *document, int position, const QString &token,
    const QUrl &url, int width, int height)
{
    if (!document || !document->textDocument() || token.isEmpty() || width <= 0 || height <= 0)
        return position;

    QTextDocument *doc = document->textDocument();
    QTextCursor cursor(doc);
    cursor.setPosition(qBound(0, position, qMax(0, doc->characterCount() - 1))); //把文本光标移到指定位置。

    QTextImageFormat format;
    format.setName(url.toString());
    //按素材比例给宽高：富文本图片会拉伸到给定矩形，正方形会把 122×100 压扁
    format.setWidth(width);
    format.setHeight(height);
    //alt 既给无障碍用，也是取文本时识别"这是表情而不是图片消息"的依据
    format.setProperty(QTextFormat::ImageAltText, token);
    //每个表情一个唯一格式号，强制相邻同款表情留在各自的 fragment 里
    format.setProperty(EmojiSerialProperty, ++_emojiSerial);
    //图片顶部贴行顶；高度不超过字体行高，整行的行高与纯文字行完全一致
    format.setVerticalAlignment(QTextCharFormat::AlignTop);
    cursor.insertImage(format); //在文档当前位置插入图片。
    refreshInlineContent();
    return cursor.position();
}

//草稿是带格式的 HTML，唯一格式号不在 HTML 里；恢复后重新编号，
//否则连打两个同款表情又会并成一个 fragment，只显示第一个
void ComposerBridge::normalizeEmoji(QQuickTextDocument *document)
{
    if (!document || !document->textDocument())
        return;
    QTextDocument *doc = document->textDocument();
    QTextCursor edit(doc);
    edit.beginEditBlock();
    const int count = doc->characterCount();
    for (int pos = 0; pos < count; ++pos) {
        QTextCursor probe(doc);
        probe.setPosition(pos); //把文本光标移到指定位置。
        const QTextCharFormat format = probe.charFormat();
        if (!format.isImageFormat())
            continue;
        QTextImageFormat image = format.toImageFormat();
        if (!image.name().startsWith(QStringLiteral("qrc:/res/emoji/")) ||
            image.property(QTextFormat::ImageAltText).toString().isEmpty()) {
            continue;
        }
        QTextCursor target(doc);
        target.setPosition(pos); //把文本光标移到指定位置。
        //文档末尾的表情后面没有字符，选区终点要夹在有效范围内
        target.setPosition(qMin(pos + 1, doc->characterCount() - 1), QTextCursor::KeepAnchor);
        image.setProperty(EmojiSerialProperty, ++_emojiSerial);
        target.setCharFormat(image);
    }
    edit.endEditBlock();
}

bool ComposerBridge::insertMention(
    QQuickTextDocument *document, int position, const QString &name, int uid)
{
    if (!document || !document->textDocument() || uid <= 0 || name.isEmpty())
        return false;
    QString clean = name;
    clean.replace(QLatin1Char('\n'), QLatin1Char(' '));
    clean.replace(QLatin1Char('\r'), QLatin1Char(' '));
    QTextCursor cursor(document->textDocument());
    cursor.setPosition(qMax(0, position)); //把文本光标移到指定位置。
    cursor.insertText(QStringLiteral("@%1 ").arg(clean)); //在当前编辑位置插入文字。
    _mentions.insert(clean, uid); //登记到提及信息。
    return true;
}
