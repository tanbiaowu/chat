#include "CallRecordCard.h"
#include "global.h"

#include <QFont>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLabel>
#include <QPainter>
#include <QPixmap>

namespace {

// 把图标统一染成深色：白气泡和绿色气泡上都看得清
QPixmap makeTintedIcon(const QString& path, int size, const QColor& color)
{
    QPixmap src(path);
    if (src.isNull()) {
        return src;
    }
    src = src.scaled(size, size, Qt::KeepAspectRatio, Qt::SmoothTransformation);

    QPixmap out(src.size());
    out.fill(Qt::transparent);
    QPainter p(&out);
    p.drawPixmap(0, 0, src);
    p.setCompositionMode(QPainter::CompositionMode_SourceIn);
    p.fillRect(out.rect(), color);
    p.end();
    return out;
}

}

CallRecordCard::CallRecordCard(ChatRole role, const QString& content, QWidget* parent)
    : BubbleFrame(role, parent)
{
    int mode = 1;
    QJsonParseError perr;
    QJsonDocument doc = QJsonDocument::fromJson(content.toUtf8(), &perr);
    if (perr.error == QJsonParseError::NoError && doc.isObject()) {
        mode = doc.object().value(QStringLiteral("mode")).toInt(1);
    }

    QWidget* body = new QWidget();
    QHBoxLayout* lay = new QHBoxLayout(body);
    lay->setContentsMargins(10, 3, 10, 3);
    lay->setSpacing(5);

    // 语音：电话听筒；视频：摄像机
    const int icon_size = 16;
    _icon_label = new QLabel(body);
    _icon_label->setFixedSize(icon_size, icon_size);
    _icon_label->setAlignment(Qt::AlignCenter);
    _icon_label->setStyleSheet(QStringLiteral("background: transparent;"));
    _icon_label->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    const QString icon_path = (mode == 2)
            ? QStringLiteral(":/res/video_chat_normal.png")
            : QStringLiteral(":/res/voice_chat_normal.png");
    _icon_label->setPixmap(makeTintedIcon(icon_path, icon_size, QColor(0x1A, 0x1B, 0x1C)));

    _text_label = new QLabel(CallRecordDisplayText(content), body);
    QFont text_font(QStringLiteral("Microsoft YaHei"));
    text_font.setPointSize(10);
    _text_label->setFont(text_font);
    _text_label->setStyleSheet(QStringLiteral("background: transparent; color: #1A1B1C;"));
    _text_label->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
    _text_label->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    lay->addWidget(_icon_label, 0, Qt::AlignVCenter);
    lay->addWidget(_text_label, 0, Qt::AlignVCenter);

    // 内容区不参与拉伸，否则气泡内部会被推开
    body->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    setWidget(body);

    // 跟 TextBubble 一个思路：ChatItemBase 的气泡列带 stretch，
    // 不卡最大宽度就会被拉成整行。
    const QMargins m = layout()->contentsMargins();
    const QSize hint = lay->sizeHint();
    setMaximumWidth(hint.width() + m.left() + m.right() + 2);
    setFixedHeight(hint.height() + m.top() + m.bottom());
}