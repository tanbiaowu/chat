#include "calldialog.h"

#include <QApplication>
#include <QCloseEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QScreen>
#include <QVBoxLayout>

CallDialog::CallDialog(QWidget* parent) : QDialog(parent)
{
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    setAttribute(Qt::WA_TranslucentBackground);
    setFixedSize(400, 520);

    // 铃声资源（qrc:/call/ring.wav / connected.wav）
    _ring_effect.setSource(QUrl(QStringLiteral("qrc:/call/ring.wav")));
    _ring_effect.setLoopCount(QSoundEffect::Infinite);
    _connected_effect.setSource(QUrl(QStringLiteral("qrc:/call/connected.wav")));
    _connected_effect.setLoopCount(1);

    SetupUi();

    _clock_timer.setInterval(1000);
    connect(&_clock_timer, &QTimer::timeout, this, &CallDialog::UpdateClock);
}

CallDialog::~CallDialog() = default;

void CallDialog::SetupUi()
{
    setStyleSheet(QStringLiteral(
        "QWidget#card { background-color: #ffffff; border-radius: 16px; }"
        "QLabel { background: transparent; }"
        "QLabel#title { color: #888888; font-size: 13px; }"
        "QLabel#name { color: #111111; font-size: 22px; font-weight: bold; }"
        "QLabel#status { color: #999999; font-size: 13px; }"
        "QLabel#timer { color: #333333; font-size: 30px; font-weight: bold; }"
        "QLabel#avatar { background-color: #07C160; border-radius: 40px; color: #ffffff; font-size: 32px; font-weight: bold; }"
        "QPushButton { border: none; border-radius: 32px; color: #ffffff; font-size: 15px; }"
        "QPushButton#accept { background-color: #07C160; }"
        "QPushButton#accept:hover { background-color: #06AD56; }"
        "QPushButton#decline { background-color: #FA5151; }"
        "QPushButton#decline:hover { background-color: #E04848; }"
        "QPushButton#mute, QPushButton#speaker { background-color: #F2F3F5; color: #333333; font-size: 13px; }"
        "QPushButton#mute:hover, QPushButton#speaker:hover { background-color: #E6E7E9; }"
    ));

    auto* card = new QWidget(this);
    card->setObjectName(QStringLiteral("card"));
    card->setGeometry(0, 0, 400, 520);

    auto* root = new QVBoxLayout(card);
    root->setContentsMargins(24, 20, 24, 24);
    root->setSpacing(12);

    _title_label = new QLabel(card);
    _title_label->setObjectName(QStringLiteral("title"));
    _title_label->setAlignment(Qt::AlignHCenter);
    root->addWidget(_title_label);

    root->addStretch(1);

    _avatar_label = new QLabel(card);
    _avatar_label->setObjectName(QStringLiteral("avatar"));
    _avatar_label->setFixedSize(80, 80);
    _avatar_label->setAlignment(Qt::AlignCenter);
    root->addWidget(_avatar_label, 0, Qt::AlignHCenter);

    _name_label = new QLabel(card);
    _name_label->setObjectName(QStringLiteral("name"));
    _name_label->setAlignment(Qt::AlignHCenter);
    root->addWidget(_name_label);

    _status_label = new QLabel(card);
    _status_label->setObjectName(QStringLiteral("status"));
    _status_label->setAlignment(Qt::AlignHCenter);
    root->addWidget(_status_label);

    _timer_label = new QLabel(card);
    _timer_label->setObjectName(QStringLiteral("timer"));
    _timer_label->setAlignment(Qt::AlignHCenter);
    _timer_label->setText(QStringLiteral("00:00"));
    _timer_label->hide();
    root->addWidget(_timer_label);

    root->addStretch(2);

    // ===== 来电/去电按钮行：接听 + 拒绝 =====
    _call_btns = new QWidget(card);
    auto* call_row = new QHBoxLayout(_call_btns);
    call_row->setContentsMargins(0, 0, 0, 0);
    call_row->setSpacing(48);

    _decline_btn = new QPushButton(QStringLiteral("拒绝"), _call_btns);
    _decline_btn->setObjectName(QStringLiteral("decline"));
    _decline_btn->setFixedSize(64, 64);
    _decline_btn->setCursor(Qt::PointingHandCursor);

    _accept_btn = new QPushButton(QStringLiteral("接听"), _call_btns);
    _accept_btn->setObjectName(QStringLiteral("accept"));
    _accept_btn->setFixedSize(64, 64);
    _accept_btn->setCursor(Qt::PointingHandCursor);

    call_row->addStretch();
    call_row->addWidget(_decline_btn);
    call_row->addWidget(_accept_btn);
    call_row->addStretch();
    root->addWidget(_call_btns);

    // ===== 通话中按钮行：静音 + 免提 + 挂断 =====
    _talk_btns = new QWidget(card);
    auto* talk_row = new QHBoxLayout(_talk_btns);
    talk_row->setContentsMargins(0, 0, 0, 0);
    talk_row->setSpacing(28);

    _mute_btn = new QPushButton(QStringLiteral("静音"), _talk_btns);
    _mute_btn->setObjectName(QStringLiteral("mute"));
    _mute_btn->setFixedSize(64, 64);
    _mute_btn->setCursor(Qt::PointingHandCursor);

    _speaker_btn = new QPushButton(QStringLiteral("免提"), _talk_btns);
    _speaker_btn->setObjectName(QStringLiteral("speaker"));
    _speaker_btn->setFixedSize(64, 64);
    _speaker_btn->setCursor(Qt::PointingHandCursor);

    // 挂断：独立按钮（不能与 _decline_btn 共用，否则会被布局 reparent 导致来电时消失）
    _hangup_btn = new QPushButton(QStringLiteral("挂断"), _talk_btns);
    _hangup_btn->setObjectName(QStringLiteral("decline"));   // 复用红色样式
    _hangup_btn->setFixedSize(64, 64);
    _hangup_btn->setCursor(Qt::PointingHandCursor);

    talk_row->addStretch();
    talk_row->addWidget(_mute_btn);
    talk_row->addWidget(_speaker_btn);
    talk_row->addWidget(_hangup_btn);
    talk_row->addStretch();
    root->addWidget(_talk_btns);

    _talk_btns->hide();

    // 接听：停铃声 → 隐藏窗口 → 通知 CallMgr
    connect(_accept_btn, &QPushButton::clicked, this, [this]() {
        StopRing();
        hide();
        emit sig_accepted();
    });

    // 拒绝/取消（来电/去电行）
    connect(_decline_btn, &QPushButton::clicked, this, [this]() {
        StopRing();
        _closed_by_user = true;
        hide();
        emit sig_declined();
    });

    // 挂断（通话中行）
    connect(_hangup_btn, &QPushButton::clicked, this, [this]() {
        StopRing();
        _closed_by_user = true;
        hide();
        emit sig_declined();
    });

    // 静音/免提：P2 媒体接入后生效，先给个状态提示
    connect(_mute_btn, &QPushButton::clicked, this, [this]() {
        _status_label->setText(QStringLiteral("静音需媒体接入后生效（P2）"));
    });
    connect(_speaker_btn, &QPushButton::clicked, this, [this]() {
        _status_label->setText(QStringLiteral("免提需媒体接入后生效（P2）"));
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
    _mode = mode;

    _title_label->setText(mode == 2 ? QStringLiteral("视频通话")
                                    : QStringLiteral("语音通话"));
    _avatar_label->setText(name.isEmpty() ? QStringLiteral("?") : name.left(1));
    _name_label->setText(name);
    _status_label->setText(mode == 2 ? QStringLiteral("邀请你视频通话…")
                                     : QStringLiteral("邀请你语音通话…"));
    _timer_label->hide();

    _call_btns->show();
    _talk_btns->hide();
    _accept_btn->show();
    _accept_btn->setText(QStringLiteral("接听"));
    _decline_btn->setText(QStringLiteral("拒绝"));

    ShowCard();
    StartRing();
}

void CallDialog::ShowOutgoing(const QString& name, int mode)
{
    _incoming = false;
    _closed_by_user = false;
    _mode = mode;

    _title_label->setText(mode == 2 ? QStringLiteral("视频通话")
                                    : QStringLiteral("语音通话"));
    _avatar_label->setText(name.isEmpty() ? QStringLiteral("?") : name.left(1));
    _name_label->setText(name);
    _status_label->setText(QStringLiteral("正在呼叫…"));
    _timer_label->hide();

    _call_btns->show();
    _talk_btns->hide();
    _accept_btn->hide();
    _decline_btn->setText(QStringLiteral("取消"));

    ShowCard();
}

void CallDialog::SetStatus(const QString& text)
{
    _status_label->setText(text);
}

void CallDialog::ShowConnected()
{
    StopRing();
    PlayConnectedTone();

    _status_label->setText(QStringLiteral("通话中"));
    _timer_label->setText(QStringLiteral("00:00"));
    _timer_label->show();

    _call_btns->hide();
    _talk_btns->show();

    _call_elapsed.start();
    _clock_timer.start();

    ShowCard();
}

void CallDialog::ShowEnded(const QString& text)
{
    StopRing();
    _clock_timer.stop();
    _timer_label->hide();

    _status_label->setText(text);
    _call_btns->hide();
    _talk_btns->hide();

    ShowCard();
}

void CallDialog::UpdateClock()
{
    if (!_call_elapsed.isValid()) {
        return;
    }
    const qint64 secs = _call_elapsed.elapsed() / 1000;
    const QString mm = QString::number(secs / 60).rightJustified(2, QLatin1Char('0'));
    const QString ss = QString::number(secs % 60).rightJustified(2, QLatin1Char('0'));
    _timer_label->setText(QStringLiteral("%1:%2").arg(mm, ss));
}

void CallDialog::StartRing()
{
    _ring_effect.setLoopCount(QSoundEffect::Infinite);
    _ring_effect.play();
}

void CallDialog::StopRing()
{
    _ring_effect.stop();
}

void CallDialog::PlayConnectedTone()
{
    _connected_effect.setLoopCount(1);
    _connected_effect.play();
}

void CallDialog::closeEvent(QCloseEvent* event)
{
    StopRing();
    _clock_timer.stop();
    if (!_closed_by_user) {
        _closed_by_user = true;
        emit sig_declined();
    }
    QDialog::closeEvent(event);
}

void CallDialog::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        _dragging = true;
        _drag_offset = event->globalPos() - frameGeometry().topLeft();
        event->accept();
        return;
    }
    QDialog::mousePressEvent(event);
}

void CallDialog::mouseMoveEvent(QMouseEvent* event)
{
    if (_dragging && (event->buttons() & Qt::LeftButton)) {
        move(event->globalPos() - _drag_offset);
        event->accept();
        return;
    }
    QDialog::mouseMoveEvent(event);
}

void CallDialog::mouseReleaseEvent(QMouseEvent* event)
{
    _dragging = false;
    QDialog::mouseReleaseEvent(event);
}
