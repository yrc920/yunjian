#ifndef IMAGECROPPER_H
#define IMAGECROPPER_H

#include <QColor>
#include <QImage>
#include <QQuickPaintedItem>
#include <QRectF>
#include <QString>
#include <QtQml/qqmlregistration.h>
#include <QUrl>

//头像编辑视图：图片解码、正方形选区与 PNG 输出留在 Gui/Quick 边界。
class ImageCropper : public QQuickPaintedItem
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(bool ready READ ready NOTIFY imageChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
    Q_PROPERTY(QString previewSource READ previewSource NOTIFY cropChanged)
    Q_PROPERTY(
        QColor backgroundColor READ backgroundColor WRITE setBackgroundColor NOTIFY colorsChanged)
    Q_PROPERTY(QColor maskColor READ maskColor WRITE setMaskColor NOTIFY colorsChanged)
    Q_PROPERTY(QColor frameColor READ frameColor WRITE setFrameColor NOTIFY colorsChanged)

public:
    explicit ImageCropper(QQuickItem *parent = nullptr);
    //只有图片已经成功解码时，裁剪区才可用。
    bool ready() const { return !_image.isNull(); }
    QString error() const { return _error; }
    QString previewSource() const { return _preview; }
    QColor backgroundColor() const { return _backgroundColor; }
    QColor maskColor() const { return _maskColor; }
    QColor frameColor() const { return _frameColor; }
    void setBackgroundColor(const QColor &color);
    void setMaskColor(const QColor &color);
    void setFrameColor(const QColor &color);
    void paint(QPainter *painter) override;

    Q_INVOKABLE bool loadImage(const QUrl &url);
    Q_INVOKABLE void resetCrop();
    Q_INVOKABLE void zoom(qreal factor);
    Q_INVOKABLE void moveCrop(qreal dx, qreal dy);
    Q_INVOKABLE bool saveAvatar();
    Q_INVOKABLE void clear();

signals:
    void imageChanged();
    void errorChanged();
    void cropChanged();
    void colorsChanged();
    void saved();

protected:
    void geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseUngrabEvent() override;
    void hoverMoveEvent(QHoverEvent *event) override;
    void hoverLeaveEvent(QHoverEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    enum Handle {
        Outside,
        Inside,
        Left,
        Right,
        Top,
        Bottom,
        TopLeft,
        TopRight,
        BottomLeft,
        BottomRight
    };
    QRectF imageRect() const;
    QRectF displayCrop() const;
    qreal displayScale() const;
    qreal minimumSide() const;
    Handle handleAt(const QPointF &position) const;
    void updateCursor(Handle handle);
    void setCrop(const QRectF &crop);
    void setError(const QString &message);
    QImage croppedImage(int side) const;

    QImage _image; //用于裁剪的原图。
    QRectF _crop; //以原图像素为单位的当前裁剪框。
    QString _error; //加载或保存失败时面板显示的提示。
    QString _preview; //裁剪视图使用的预览来源。
    QColor _backgroundColor = QColor(0x29, 0x38, 0x30); //预览底色，由编辑器跟着主题设置。
    QColor _maskColor = QColor(0, 0, 0, 150); //裁剪框外显示的遮罩色。
    QColor _frameColor = Qt::white; //裁剪框边缘与控制点的颜色。
    Handle _dragHandle = Outside; //本次拖动操作作用于哪个把手或区域。
    QPointF _dragStart; //按下时的起始位置，用于计算拖动距离。
    QRectF _dragCrop; //按下时的裁剪框，拖动以它为基准。
    int _ownerUid = 0; //打开编辑器时的账号，提交前用来核对当前账号。
    QString _ownerPath; //本次编辑对应的账号存储路径。
};

#endif // IMAGECROPPER_H
