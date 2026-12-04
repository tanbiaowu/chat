#include "CallRecordCard.h"
#include "global.h"

#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QJsonParseError>

CallRecordCard::CallRecordCard(const QString& content, QWidget* parent)
    : QWidget(parent)
{
    // 语音/视频由 mode 决定；具体结论（时长/未接/拒绝…）走统一文案
    QString kind = QStringLiteral("语音通话");
    QJsonParseError perr;
    const QJsonDocument doc = QJsonDocument::fromJson(content.toUtf8(), &perr);
    if (perr.error == QJsonParseError::NoError && doc.isObject()) {
        if (doc.object().value(QStringLiteral("mode")).toInt(1) == 2) {
            kind = QStringLiteral("视频通话");
        }
    }
    _text = kind + QStringLiteral(" · ") + CallRecordDisplayText(content);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 6, 0, 6);
    layout->setSpacing(0);

    _label = new QLabel(_text, this);
    _label->setObjectName(QStringLiteral("callRecord"));
    _label->setAlignment(Qt::AlignCenter);
    _label->setStyleSheet(QStringLiteral(
        "QLabel#callRecord {"
        "  background-color: #EDEDED;"
        "  color: #8A8A8A;"
        "  font-family: \"Microsoft YaHei\";"
        "  font-size: 12px;"
        "  border-radius: 9px;"
        "  padding: 4px 12px;"
        "}"));

    layout->addStretch(1);
    layout->addWidget(_label, 0, Qt::AlignCenter);
    layout->addStretch(1);

    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
}
