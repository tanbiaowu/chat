#include "calldialog.h"

#include <QApplication>
#include <QCloseEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScreen>
#include <QVBoxLayout>

CallDialog::CallDialog(QWidget* parent) : QDialog(parent)
{
    SetupUi();
    _beep_timer.setInterval(2000);
    connect(&_beep_timer, &QTimer::timeout, this, []() {
        QApplication::beep();
    });
}

CallDialog::~CallDialog() = default;

void CallDialog::SetupUi()
{
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    setFixedSize(340, 230);
    setStyleSheet(QStringLiteral(
        "QDialog { background-color: #2b2b2b; border-radius: 12px; }"
        "QLabel#name { color: #ffffff; font-size: 18px; font-weight: bold; }"
        "QLabel#status { color: #b8b8b8; font-size: 13px; }"
        "QLabel#avatar { background-color: #4a4a4a; border-radius: 32px; color: #ffffff; font-size: 22px; }"
        "QPushButton#accept { background-color: #27ae60; color: #ffffff; border: none; border-radius: 18px; font-size: 14px; }"
        "QPushButton#accept:hover { background-color: #2ecc71; }"
        "QPushButton#decline { background-color: #c0392b; color: #ffffff; border: none; border-radius: 18px; font-size: 14px; }"
        "QPushButton#decline:hover { background-color: #e74c3c; }"
    ));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(24, 20, 24, 20);
    root->setSpacing(10);

    _avatar_label = new QLabel(this);
    _avatar_label->setObjectName(QStringLiteral("avatar"));
    _avatar_label->setFixedSize(64, 64);
    _avatar_label->setAlignment(Qt::AlignCenter);
    _avatar_label->setText(QStringLiteral("?"));
    root->addWidget(_avatar_label, 0, Qt::AlignHCenter);

    _name_label = new QLabel(this);
    _name_label->setObjectName(QStringLiteral("name"));
    _name_label->setAlignment(Qt::AlignCenter);
    root->addWidget(_name_label);

    _status_label = new QLabel(this);
    _status_label->setObjectName(QStringLiteral("status"));
    _status_label->setAlignment(Qt::AlignCenter);
    root->addWidget(_status_label);

    root->addStretch();

    auto* btn_row = new QHBoxLayout();
    btn_row->setSpacing(16);

    _decline_btn = new QPushButton(QStringLiteral("拒绝"), this);
    _decline_btn->setObjectName(QStringLiteral("decline"));
    _decline_btn->setFixedHeight(36);
    _decline_btn->setCursor(Qt::PointingHandCursor);

    _accept_btn = new QPushButton(QStringLiteral("接听"), this);
    _accept_btn->setObjectName(QStringLiteral("accept"));
    _accept_btn->setFixedHeight(36);
    _accept_btn->setCursor(Qt::PointingHandCursor);

    btn_row->addWidget(_decline_btn);
    btn_row->addWidget(_accept_btn);
    root->addLayout(btn_row);

    connect(_accept_btn, &QPushButton::clicked, this, [this]() {
        _beep_timer.stop();
        hide();
        emit sig_accepted();
    });

    connect(_decline_btn, &QPushButton::clicked, this, [this]() {
        _beep_timer.stop();
        _closed_by_user = true;
        hide();
        emit sig_declined();
    });
}

void CallDialog::ShowCard()
{
    if (parentWidget()) {
        move(parentWidget()->window()->geometry().center() - rect().center());
    }
    else if (auto* screen = QGuiApplication::primaryScreen()) {
        const QRect avail = screen->availableGeometry();
        move(avail.center() - rect().center());
    }

    show();
    raise();
    activateWindow();
}

void CallDialog::ShowIncoming(const QString& name, int mode)
{
    _incoming = true;
    _closed_by_user = false;

    _avatar_label->setText(name.isEmpty() ? QStringLiteral("?") : name.left(1));
    _name_label->setText(name);
    _status_label->setText(mode == 2 ? QStringLiteral("邀请你视频通话…")
                                     : QStringLiteral("邀请你语音通话…"));
    _accept_btn->setText(QStringLiteral("接听"));
    _accept_btn->setVisible(true);
    _decline_btn->setText(QStringLiteral("拒绝"));
    _decline_btn->setVisible(true);

    ShowCard();
    QApplication::beep();
    _beep_timer.start();
}

void CallDialog::ShowOutgoing(const QString& name, int mode)
{
    _incoming = false;
    _closed_by_user = false;

    _avatar_label->setText(name.isEmpty() ? QStringLiteral("?") : name.left(1));
    _name_label->setText(name);
    _status_label->setText(mode == 2 ? QStringLiteral("正在呼叫（视频）…")
                                     : QStringLiteral("正在呼叫（语音）…"));
    _accept_btn->setVisible(false);
    _decline_btn->setText(QStringLiteral("取消"));
    _decline_btn->setVisible(true);

    ShowCard();
}

void CallDialog::SetStatus(const QString& text)
{
    _status_label->setText(text);
}

void CallDialog::ShowConnected()
{
    _beep_timer.stop();
    _status_label->setText(QStringLiteral("已接通（媒体在 P2 接入）"));
    _accept_btn->setVisible(false);
    _decline_btn->setText(QStringLiteral("挂断"));
    _decline_btn->setVisible(true);
    ShowCard();
}

void CallDialog::ShowEnded(const QString& text)
{
    _beep_timer.stop();
    _status_label->setText(text);
    _accept_btn->setVisible(false);
    _decline_btn->setVisible(false);
    ShowCard();
}

void CallDialog::closeEvent(QCloseEvent* event)
{
    _beep_timer.stop();
    if (!_closed_by_user) {
        _closed_by_user = true;
        emit sig_declined();
    }
    QDialog::closeEvent(event);
}
