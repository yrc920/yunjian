#include "imagecropper.h"

#include "core/service/fileservice.h"
#include "core/state/usermgr.h"

#include <cmath>
#include <QBuffer>
#include <QByteArray>
#include <QColor>
#include <QColorSpace>
#include <QCursor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHoverEvent>
#include <QImage>
#include <QImageReader>
#include <QIODevice>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSaveFile>
#include <QSize>
#include <QString>
#include <QUrl>
#include <QWheelEvent>
#include <utility>

//拖动和缩放使用视图坐标，真正裁剪时再换回原图像素。保存前核对账号，避免登录切换时写错目录。

namespace {
constexpr qint64 MaximumFileBytes = 16 * 1024 * 1024;
constexpr qint64 MaximumPixels = 32 * 1000 * 1000;
constexpr qreal HandleRadius = 8;
constexpr qreal ImageMargin = 18;
}

ImageCropper::ImageCropper(QQuickItem *parent) : QQuickPaintedItem(parent)
{
    setAntialiasing(true); //先启用预览绘制和指针交互，裁剪范围等图片加载后建立。
    setAcceptedMouseButtons(Qt::LeftButton); //裁剪只接管左键拖动，右键仍按宿主控件的方式处理。
    setAcceptHoverEvents(true);
    setActiveFocusOnTab(true);
}

void ImageCropper::setBackgroundColor(const QColor &color)
{
    if (_backgroundColor == color)
        return;
    _backgroundColor = color;
    emit colorsChanged();
    update();
}

void ImageCropper::setMaskColor(const QColor &color)
{
    if (_maskColor == color)
        return;
    _maskColor = color;
    emit colorsChanged();
    update();
}

void ImageCropper::setFrameColor(const QColor &color)
{
    if (_frameColor == color)
        return;
    _frameColor = color;
    emit colorsChanged();
    update();
}

//选图入口：先按文件大小和像素总量挡掉大图，再解码。
//自动应用 EXIF 方向并统一到 sRGB，避免手机照片在裁剪框里是横的或偏色
bool ImageCropper::loadImage(const QUrl &url)
{
    if (url.isEmpty())
        return false;
    clear();
    if (!url.isLocalFile()) {
        setError(tr("请选择保存在电脑上的图片"));
        return false;
    }

    QFile file(url.toLocalFile());
    //先核实这个路径仍在本机文件系统中。
    if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly)) {
        setError(tr("无法读取这张图片，请检查文件是否存在或是否有读取权限"));
        return false;
    }
    if (file.size() <= 0 || file.size() > MaximumFileBytes) {
        setError(tr("请选择不超过 16 MB 的有效图片"));
        return false;
    }

    QImageReader reader(&file);
    reader.setAutoTransform(true);
    const QByteArray format = reader.format().toLower();
    if (format != "png" && format != "jpg" && format != "jpeg" && format != "bmp" &&
        format != "webp") {
        setError(tr("图片格式不支持，请选择 PNG、JPEG、BMP 或 WebP 图片"));
        return false;
    }
    const QSize size = reader.size();
    if (!size.isValid() || qint64(size.width()) * size.height() > MaximumPixels) {
        setError(tr("图片尺寸无效或过大，请选择不超过 3200 万像素的图片"));
        return false;
    }
    QImage decoded = reader.read();
    if (decoded.isNull()) {
        setError(tr("图片无法打开，可能已损坏或格式不受支持"));
        return false;
    }
    if (qint64(decoded.width()) * decoded.height() > MaximumPixels) {
        setError(tr("图片尺寸过大，请选择不超过 3200 万像素的图片"));
        return false;
    }

    if (decoded.colorSpace().isValid())
        decoded.convertToColorSpace(QColorSpace::SRgb);
    decoded.setDevicePixelRatio(1);
    _image = std::move(decoded);
    _ownerUid = UserMgr::GetInstance()->GetUid(); //取出本次处理用的资源所有者。
    _ownerPath = UserMgr::LocalAvatarPath();
    emit imageChanged();
    resetCrop(); //提交算出的裁剪范围，由统一的入口限制在原图内。
    return true;
}

void ImageCropper::clear()
{
    _dragHandle = Outside; //本轮拖动结束，后续移动不再改动裁剪框。
    _image = QImage();
    _crop = QRectF();
    _preview.clear(); //清空裁剪预览。
    _ownerUid = 0; //重置资源所有者。
    _ownerPath.clear(); //清空文件路径。
    unsetCursor(); //根据当前区域更新鼠标样式，提示这里可以怎样拖动。
    setError({});
    emit imageChanged();
    emit cropChanged();
    update();
}

//图片按比例完整放进控件（上下或左右留白），裁剪坐标仍以原图像素为准
QRectF ImageCropper::imageRect() const
{
    //按包含式缩放计算预览中真正显示图片的矩形。
    if (!ready() || width() <= ImageMargin * 2 || height() <= ImageMargin * 2)
        return {};
    QSizeF size = _image.size();
    size.scale(QSizeF(width() - ImageMargin * 2, height() - ImageMargin * 2), Qt::KeepAspectRatio);
    return QRectF(QPointF((width() - size.width()) / 2, (height() - size.height()) / 2), size);
}

//原图与控件之间的比例；显示、拖动都要经过它换算
qreal ImageCropper::displayScale() const
{
    //用显示区域和原图尺寸换算之后拖动需要的比例。
    return ready() ? imageRect().width() / _image.width() : 0;
}

//把原图坐标系里的选区换算成控件坐标系，绘制和命中测试共用
QRectF ImageCropper::displayCrop() const
{
    const qreal scale = displayScale(); //将原图坐标中的裁剪框映射到预览位置。
    return QRectF(imageRect().topLeft() + _crop.topLeft() * scale, _crop.size() * scale);
}

//选区最小 32 像素，既保证输出可用，也不让手柄挤在一起
qreal ImageCropper::minimumSide() const
{
    return qMin(32, qMin(_image.width(), _image.height()));
}

//默认取原图中央最大的正方形，短边用满
void ImageCropper::resetCrop()
{
    if (!ready())
        return;
    const qreal side = qMin(_image.width(), _image.height()); //按下面的边界取值，避免读到范围之外。
    //提交算出的裁剪范围，由统一的入口限制在原图内。
    setCrop(QRectF((_image.width() - side) / 2, (_image.height() - side) / 2, side, side));
}

//所有交互最终都落到这里：强制正方形、限制在图片内，并重新生成预览
void ImageCropper::setCrop(const QRectF &crop)
{
    if (!ready())
        return;
    const qreal side =
        qBound(minimumSide(), crop.width(), qreal(qMin(_image.width(), _image.height())));
    const QRectF bounded(qBound(qreal(0), crop.x(), _image.width() - side),
        qBound(qreal(0), crop.y(), _image.height() - side), side, side);
    if (_crop == bounded && !_preview.isEmpty())
        return;
    _crop = bounded;
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    croppedImage(128).save(&buffer, "PNG");
    _preview = QStringLiteral("data:image/png;base64,") + QString::fromLatin1(png.toBase64());
    emit cropChanged();
    update();
}

//按选区输出正方形图；预览用 128，保存用 512
QImage ImageCropper::croppedImage(int side) const
{
    if (!ready() || _crop.isEmpty())
        return {};
    QImage result(side, side, QImage::Format_ARGB32_Premultiplied);
    result.setColorSpace(QColorSpace::SRgb);
    result.fill(Qt::transparent);
    QPainter painter(&result);
    painter.setRenderHint(QPainter::SmoothPixmapTransform); //让预览缩放和裁剪框边缘更平滑。
    painter.drawImage(QRectF(0, 0, side, side), _image, _crop); //先把原图绘制到预览区。
    return result;
}

//以选区中心缩放：factor > 1 缩小选区（画面看起来放大），< 1 反之
void ImageCropper::zoom(qreal factor)
{
    if (!ready() || !std::isfinite(factor) || factor <= 0)
        return;
    const qreal side =
        qBound(minimumSide(), _crop.width() / factor, qreal(qMin(_image.width(), _image.height())));
    //提交算出的裁剪范围，由统一的入口限制在原图内。
    setCrop(QRectF(_crop.center() - QPointF(side / 2, side / 2), QSizeF(side, side)));
}

//dx/dy 是控件像素，换算成原图像素后再移动
void ImageCropper::moveCrop(qreal dx, qreal dy)
{
    const qreal scale = displayScale();
    if (!ready() || scale <= 0 || !std::isfinite(dx) || !std::isfinite(dy))
        return;
    setCrop(_crop.translated(dx / scale, dy / scale)); //提交算出的裁剪范围，由统一的入口限制在原图内。
}

//绘制顺序：底图 → 选区外压暗 → 圆角框与虚线 → 8 个手柄
void ImageCropper::paint(QPainter *painter)
{
    painter->setRenderHint(QPainter::Antialiasing); //让预览缩放和裁剪框边缘更平滑。
    painter->setRenderHint(QPainter::SmoothPixmapTransform); //让预览缩放和裁剪框边缘更平滑。
    painter->fillRect(boundingRect(), _backgroundColor); //给裁剪区域之外的预览绘制遮罩。
    if (!ready() || imageRect().isEmpty())
        return;

    painter->drawImage(imageRect(), _image); //先把原图绘制到预览区。
    const QRectF crop = displayCrop(); //用这个矩形表示原图或裁剪区在当前坐标系中的范围。
    QPainterPath outside;
    outside.addRect(imageRect());
    QPainterPath selected;
    selected.addRoundedRect(crop, crop.width() * 0.24, crop.height() * 0.24);
    painter->fillPath(outside.subtracted(selected), _maskColor);
    painter->setPen(QPen(_frameColor, 1.5));
    painter->drawPath(selected);
    painter->setPen(QPen(_frameColor, 1, Qt::DashLine));
    painter->drawRect(crop); //勾出裁剪框或拖动把手的边缘。
    painter->setPen(Qt::NoPen);
    painter->setBrush(_frameColor);
    //把这个点作为当前拖动或缩放的基准位置。
    const QPointF handles[] = {crop.topLeft(), QPointF(crop.center().x(), crop.top()),
        crop.topRight(), QPointF(crop.left(), crop.center().y()),
        QPointF(crop.right(), crop.center().y()), crop.bottomLeft(),
        QPointF(crop.center().x(), crop.bottom()), crop.bottomRight()};
    for (const auto &point : handles)
        painter->drawRoundedRect(QRectF(point - QPointF(3, 3), QSizeF(6, 6)), 1, 1);
}

//先判 8 个角/边手柄，再判是否落在选区内；手柄半径比视觉尺寸大，便于点中
ImageCropper::Handle ImageCropper::handleAt(const QPointF &position) const
{
    if (!ready() || imageRect().isEmpty())
        return Outside;
    const QRectF crop = displayCrop(); //用这个矩形表示原图或裁剪区在当前坐标系中的范围。
    const std::pair<QPointF, Handle> handles[] = {{crop.topLeft(), TopLeft},
        {crop.topRight(), TopRight}, {crop.bottomLeft(), BottomLeft},
        {crop.bottomRight(), BottomRight}, {QPointF(crop.left(), crop.center().y()), Left},
        {QPointF(crop.right(), crop.center().y()), Right},
        {QPointF(crop.center().x(), crop.top()), Top},
        {QPointF(crop.center().x(), crop.bottom()), Bottom}};
    for (const auto &handle : handles) {
        const QPointF offset = position - handle.first; //把这个点作为当前拖动或缩放的基准位置。
        if (qAbs(offset.x()) <= HandleRadius && qAbs(offset.y()) <= HandleRadius)
            return handle.second;
    }
    return crop.contains(position) ? Inside : Outside; //区分裁剪框内外，编辑器用它选择光标。
}

void ImageCropper::updateCursor(Handle handle)
{
    switch (handle) {
    case Inside:
        setCursor(Qt::SizeAllCursor); //根据当前区域更新鼠标样式，提示这里可以怎样拖动。
        break;
    case Left:
    case Right:
        setCursor(Qt::SizeHorCursor); //根据当前区域更新鼠标样式，提示这里可以怎样拖动。
        break;
    case Top:
    case Bottom:
        setCursor(Qt::SizeVerCursor); //根据当前区域更新鼠标样式，提示这里可以怎样拖动。
        break;
    case TopLeft:
    case BottomRight:
        setCursor(Qt::SizeFDiagCursor); //根据当前区域更新鼠标样式，提示这里可以怎样拖动。
        break;
    case TopRight:
    case BottomLeft:
        setCursor(Qt::SizeBDiagCursor); //根据当前区域更新鼠标样式，提示这里可以怎样拖动。
        break;
    default:
        unsetCursor(); //根据当前区域更新鼠标样式，提示这里可以怎样拖动。
        break;
    }
}

void ImageCropper::mousePressEvent(QMouseEvent *event)
{
    _dragHandle = handleAt(event->position());
    if (event->button() != Qt::LeftButton || _dragHandle == Outside) {
        _dragHandle = Outside; //本轮拖动结束，后续移动不再改动裁剪框。
        event->ignore(); //这次输入不属于裁剪操作，交给外层控件。
        return;
    }
    forceActiveFocus(Qt::MouseFocusReason);
    _dragStart = event->position();
    _dragCrop = _crop;
    updateCursor(_dragHandle);
    event->accept(); //由裁剪编辑器接管这次输入。
}

void ImageCropper::mouseMoveEvent(QMouseEvent *event)
{
    const qreal scale = displayScale();
    if (_dragHandle == Outside || scale <= 0) {
        event->ignore(); //这次输入不属于裁剪操作，交给外层控件。
        return;
    }
    const QPointF delta = (event->position() - _dragStart) / scale; //把这个点作为当前拖动或缩放的基准位置。
    if (_dragHandle == Inside) {
        setCrop(_dragCrop.translated(delta)); //提交算出的裁剪范围，由统一的入口限制在原图内。
        event->accept(); //由裁剪编辑器接管这次输入。
        return;
    }

    //拖动边或角时保持正方形：以对角为锚点，边长同时受图片边界约束
    const int sx = (_dragHandle == Left || _dragHandle == TopLeft || _dragHandle == BottomLeft) ? -1
                   : (_dragHandle == Right || _dragHandle == TopRight || _dragHandle == BottomRight)
                       ? 1
                       : 0;
    const int sy =
        (_dragHandle == Top || _dragHandle == TopLeft || _dragHandle == TopRight)            ? -1
        : (_dragHandle == Bottom || _dragHandle == BottomLeft || _dragHandle == BottomRight) ? 1
                                                                                             : 0;
    const qreal anchorX = sx < 0 ? _dragCrop.right() : _dragCrop.left();
    const qreal anchorY = sy < 0 ? _dragCrop.bottom() : _dragCrop.top();
    qreal change = sx ? sx * delta.x() : sy * delta.y();
    if (sx && sy && qAbs(delta.y()) > qAbs(delta.x()))
        change = sy * delta.y();
    const qreal maximumX =
        sx ? (sx > 0 ? _image.width() - anchorX : anchorX)
           : 2 * qMin(_dragCrop.center().x(), _image.width() - _dragCrop.center().x());
    const qreal maximumY =
        sy ? (sy > 0 ? _image.height() - anchorY : anchorY)
           : 2 * qMin(_dragCrop.center().y(), _image.height() - _dragCrop.center().y());
    //按下面的边界取值，避免读到范围之外。
    const qreal side = qBound(minimumSide(), _dragCrop.width() + change, qMin(maximumX, maximumY));
    const qreal x = sx ? (sx > 0 ? anchorX : anchorX - side) : _dragCrop.center().x() - side / 2;
    const qreal y = sy ? (sy > 0 ? anchorY : anchorY - side) : _dragCrop.center().y() - side / 2;
    setCrop(QRectF(x, y, side, side)); //提交算出的裁剪范围，由统一的入口限制在原图内。
    event->accept(); //由裁剪编辑器接管这次输入。
}

void ImageCropper::mouseReleaseEvent(QMouseEvent *event)
{
    _dragHandle = Outside; //本轮拖动结束，后续移动不再改动裁剪框。
    updateCursor(handleAt(event->position()));
    event->accept(); //由裁剪编辑器接管这次输入。
}

void ImageCropper::mouseUngrabEvent()
{
    _dragHandle = Outside; //本轮拖动结束，后续移动不再改动裁剪框。
    unsetCursor(); //根据当前区域更新鼠标样式，提示这里可以怎样拖动。
}

void ImageCropper::hoverMoveEvent(QHoverEvent *event)
{
    //根据鼠标落入的位置显示对应的拖动或缩放光标。
    if (_dragHandle == Outside)
        updateCursor(handleAt(event->position()));
}

void ImageCropper::hoverLeaveEvent(QHoverEvent *)
{
    if (_dragHandle == Outside)
        unsetCursor(); //根据当前区域更新鼠标样式，提示这里可以怎样拖动。
}

//滚轮按 120 一格换算成缩放倍数；触控板给的是像素增量
void ImageCropper::wheelEvent(QWheelEvent *event)
{
    if (!ready()) {
        event->ignore(); //这次输入不属于裁剪操作，交给外层控件。
        return;
    }
    const qreal delta = event->angleDelta().y() != 0 ? event->angleDelta().y() / 120.0
                                                     : event->pixelDelta().y() / 40.0;
    zoom(std::pow(1.12, delta));
    event->accept(); //由裁剪编辑器接管这次输入。
}

//键盘：方向键移动 1 像素（Shift 为 10），+/- 缩放，Home 重置
void ImageCropper::keyPressEvent(QKeyEvent *event)
{
    if (!ready()) {
        QQuickPaintedItem::keyPressEvent(event);
        return;
    }
    const qreal step = event->modifiers().testFlag(Qt::ShiftModifier) ? 10 : 1;
    switch (event->key()) {
    case Qt::Key_Left:
        moveCrop(-step, 0);
        break;
    case Qt::Key_Right:
        moveCrop(step, 0);
        break;
    case Qt::Key_Up:
        moveCrop(0, -step);
        break;
    case Qt::Key_Down:
        moveCrop(0, step);
        break;
    case Qt::Key_Plus:
    case Qt::Key_Equal:
        zoom(1.1);
        break;
    case Qt::Key_Minus:
        zoom(1 / 1.1);
        break;
    case Qt::Key_Home:
        resetCrop(); //提交算出的裁剪范围，由统一的入口限制在原图内。
        break;
    default:
        QQuickPaintedItem::keyPressEvent(event);
        return;
    }
    event->accept(); //由裁剪编辑器接管这次输入。
}

void ImageCropper::geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry)
{
    QQuickPaintedItem::geometryChange(newGeometry, oldGeometry);
    _dragHandle = Outside; //本轮拖动结束，后续移动不再改动裁剪框。
    update();
}

void ImageCropper::setError(const QString &message)
{
    if (_error == message)
        return;
    _error = message;
    emit errorChanged();
}

//保存前重新核对账号与路径：打开编辑器后切换账号或网关时不能写进别人的目录
bool ImageCropper::saveAvatar()
{
    setError({});
    if (!ready()) {
        setError(tr("请先选择一张图片"));
        return false;
    }
    auto mgr = UserMgr::GetInstance();
    const QString path = mgr->LocalAvatarPath();
    if (_ownerUid <= 0 || mgr->GetUid() != _ownerUid || path != _ownerPath) {
        setError(tr("登录账号已变化，请重新打开头像编辑"));
        return false;
    }
    //先建好保存目录，之后才能创建目标文件。
    if (path.isEmpty() || !QDir().mkpath(QFileInfo(path).absolutePath())) {
        setError(tr("无法创建头像文件夹，请检查应用数据目录的权限和磁盘空间"));
        return false;
    }
    QByteArray png;
    QBuffer buffer(&png);
    if (!buffer.open(QIODevice::WriteOnly) || !croppedImage(512).save(&buffer, "PNG")) {
        setError(tr("头像生成失败，请重新选择图片后重试"));
        return false;
    }
    //QSaveFile 先写临时文件再原子替换，写到一半失败不会留下半个头像
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(png) != png.size() || !file.commit()) {
        setError(tr("头像保存失败，请检查磁盘空间和写入权限"));
        return false;
    }
    if (!mgr->SetLocalAvatar(png)) {
        setError(tr("账号状态已变化，请重新打开头像编辑"));
        return false;
    }
    //本机头像已经落盘，上传失败也不回滚；同步进度由个人资料页展示。
    //这里不等待上传结果，弹窗关闭后用户可以继续聊天。
    FileService::GetInstance()->UploadAvatar(path);
    emit saved();
    return true;
}
