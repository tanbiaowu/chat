#include "calldialog.h"

#include <QApplication>
#include <QCloseEvent>
#include <QDebug>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPixmap>
#include <QPushButton>
#include <QScreen>
#include <QStyle>
#include <QVBoxLayout>

CallDialog::CallDialog(QWidget* parent) : QDialog(parent)
{
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    resize(360, 640);   // 9:16 竖屏比例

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
        "QWidget#bg { background-color: #000000; }"
        "QWidget#bg { background-color: #000000; }"
        "QWidget#card { background-color: #5b5957; border-radius: 0px; }"
        "QLabel { background: transparent; color: #ffffff; }"
        "QLabel#title { color: #dddddd; font-size: 15px; }"
        "QLabel#name { color: #ffffff; font-size: 22px; font-weight: bold; }"
        "QLabel#status { color: #cccccc; font-size: 14px; }"
        "QLabel#timer { color: #ffffff; font-size: 28px; font-weight: bold; }"
        "QLabel#avatar { background-color: #07C160; border-radius: 50px; color: #ffffff; font-size: 40px; font-weight: bold; }"
        "QLabel#remoteVideo { background-color: #1A1A1A; border-radius: 0px; color: #777777; font-size: 14px; }"
        "QLabel#localVideo { background-color: #1A1A1A; border: 1px solid #3A3A3A; border-radius: 0px; }"
        "QPushButton { border: none; border-radius: 30px; color: #ffffff; font-size: 24px; }"
        "QPushButton#accept { background-color: #07C160; border-radius: 27px; }"
        "QPushButton#accept:hover { background-color: #06AD56; }"
        "QPushButton#decline { background-color: #FA5151; border-radius: 27px; }"
        "QPushButton#decline:hover { background-color: #E04848; }"
        "QPushButton#mute, QPushButton#speaker, QPushButton#camera { background-color: #ffffff; border-radius: 27px; }"
        "QPushButton#mute[on=\"false\"], QPushButton#speaker[on=\"false\"], QPushButton#camera[on=\"false\"] { background-color: #3a3a3a; }"
        "QPushButton#hangup { background-color: #FA5151; border-radius: 27px; }"
        "QPushButton#hangup:hover { background-color: #E04848; }"
        "QPushButton#min, QPushButton#max, QPushButton#close { background-color: transparent; color: #cccccc; font-size: 14px; border-radius: 4px; }"
        "QPushButton#min:hover, QPushButton#max:hover { background-color: rgba(255, 255, 255, 60); }"
        "QPushButton#close:hover { background-color: #FA5151; color: #ffffff; }"
    ));

    // 底层黑色背景，铺满整个窗口
    auto* bg = new QWidget(this);
    bg->setObjectName(QStringLiteral("bg"));
    bg->setGeometry(0, 0, width(), height());

    // 顶部标题栏（整个顶部一行，可拖拽）
    auto* title_bar = new QWidget(bg);
    title_bar->setObjectName(QStringLiteral("titleBar"));
    title_bar->setGeometry(0, 0, width(), 40);
    title_bar->installEventFilter(this);

    auto* card = new QWidget(bg);
    card->setObjectName(QStringLiteral("card"));
    card->setGeometry(0, 0, width(), height());

    // 右上角窗口按钮：最小化、最大化、关闭（都在外层 bg 上，永远贴窗口右上角）
    _min_btn = new QPushButton(QStringLiteral("—"), bg);
    _min_btn->setObjectName(QStringLiteral("min"));
    _min_btn->setFixedSize(28, 28);
    _min_btn->setCursor(Qt::PointingHandCursor);
    _min_btn->setToolTip(QStringLiteral("最小化"));
    connect(_min_btn, &QPushButton::clicked, this, &QDialog::showMinimized);

    _max_btn = new QPushButton(QStringLiteral("□"), bg);
    _max_btn->setObjectName(QStringLiteral("max"));
    _max_btn->setFixedSize(28, 28);
    _max_btn->setCursor(Qt::PointingHandCursor);
    _max_btn->setToolTip(QStringLiteral("全屏"));
    connect(_max_btn, &QPushButton::clicked, this, [this]() {
        if (isFullScreen()) {
            showNormal();
        } else {
            showFullScreen();
        }
    });

    _close_btn = new QPushButton(QStringLiteral("×"), bg);
    _close_btn->setObjectName(QStringLiteral("close"));
    _close_btn->setFixedSize(28, 28);
    _close_btn->setCursor(Qt::PointingHandCursor);
    _close_btn->setToolTip(QStringLiteral("关闭"));
    connect(_close_btn, &QPushButton::clicked, this, [this]() {
        StopRing();
        _closed_by_user = true;
        hide();
        emit sig_declined();
    });

    auto* root = new QVBoxLayout(card);
    root->setContentsMargins(24, 0, 24, 32);
    root->setSpacing(16);

    // ===== 远端画面（视频通话时铺满整个 card，绝对定位，不参与布局）=====
    _remote_video = new QLabel(card);
    _remote_video->setObjectName(QStringLiteral("remoteVideo"));
    _remote_video->setAlignment(Qt::AlignHCenter | Qt::AlignVCenter);
    _remote_video->setScaledContents(false);
    _remote_video->setText(QStringLiteral("正在建立视频…"));
    _remote_video->hide();

    root->addStretch(1);

    _avatar_label = new QLabel(card);
    _avatar_label->setObjectName(QStringLiteral("avatar"));
    _avatar_label->setFixedSize(100, 100);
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

    //通话质量一行（P5）：接通后由 CallMgr 每秒推一次
    _stats_label = new QLabel(card);
    _stats_label->setObjectName(QStringLiteral("stats"));
    _stats_label->setAlignment(Qt::AlignHCenter);
    _stats_label->setStyleSheet(QStringLiteral("color: #8C8C8C; font-size: 11px;"));
    _stats_label->hide();
    root->addWidget(_stats_label);

    root->addStretch(2);

    // ===== 来电/去电按钮行：拒绝 + 接听（圆形图标，下面文字）=====
    _call_btns = new QWidget(card);
    auto* call_row = new QHBoxLayout(_call_btns);
    call_row->setContentsMargins(0, 0, 0, 0);
    call_row->setSpacing(60);

    // 拒绝按钮 + 下面文字
    auto* decline_widget = new QWidget(_call_btns);
    auto* decline_layout = new QVBoxLayout(decline_widget);
    decline_layout->setContentsMargins(0, 0, 0, 0);
    decline_layout->setSpacing(8);
    _decline_btn = new QPushButton(decline_widget);
    _decline_btn->setObjectName(QStringLiteral("decline"));
    _decline_btn->setFixedSize(55, 55);
    _decline_btn->setCursor(Qt::PointingHandCursor);
    _decline_btn->setIcon(QIcon(QStringLiteral(":/res/hangup.png")));
    _decline_btn->setIconSize(QSize(28, 28));
    auto* decline_text = new QLabel(QStringLiteral("拒绝"), decline_widget);
    decline_text->setAlignment(Qt::AlignHCenter);
    decline_text->setStyleSheet(QStringLiteral("color: white; font-size: 12px;"));
    decline_layout->addWidget(_decline_btn, 0, Qt::AlignHCenter);
    decline_layout->addWidget(decline_text, 0, Qt::AlignHCenter);

    // 接听按钮 + 下面文字
    auto* accept_widget = new QWidget(_call_btns);
    auto* accept_layout = new QVBoxLayout(accept_widget);
    accept_layout->setContentsMargins(0, 0, 0, 0);
    accept_layout->setSpacing(8);
    _accept_btn = new QPushButton(accept_widget);
    _accept_btn->setObjectName(QStringLiteral("accept"));
    _accept_btn->setFixedSize(55, 55);
    _accept_btn->setCursor(Qt::PointingHandCursor);
    _accept_btn->setIcon(QIcon(QStringLiteral(":/res/accept.png")));
    _accept_btn->setIconSize(QSize(28, 28));
    auto* accept_text = new QLabel(QStringLiteral("接听"), accept_widget);
    accept_text->setAlignment(Qt::AlignHCenter);
    accept_text->setStyleSheet(QStringLiteral("color: white; font-size: 12px;"));
    accept_layout->addWidget(_accept_btn, 0, Qt::AlignHCenter);
    accept_layout->addWidget(accept_text, 0, Qt::AlignHCenter);

    call_row->addStretch();
    call_row->addWidget(decline_widget);
    call_row->addWidget(accept_widget);
    call_row->addStretch();
    root->addWidget(_call_btns);

    // ===== 通话中按钮区 =====
    _talk_btns = new QWidget(card);
    auto* talk_main = new QVBoxLayout(_talk_btns);
    talk_main->setContentsMargins(0, 0, 0, 0);
    talk_main->setSpacing(20);

    // 上面一排：麦克风、扬声器、摄像头
    auto* top_row = new QHBoxLayout();
    top_row->setContentsMargins(0, 0, 0, 0);
    top_row->setSpacing(32);

    // 麦克风按钮 + 下面文字
    auto* mute_widget = new QWidget(_talk_btns);
    auto* mute_layout = new QVBoxLayout(mute_widget);
    mute_layout->setContentsMargins(0, 0, 0, 0);
    mute_layout->setSpacing(8);
    _mute_btn = new QPushButton(mute_widget);
    _mute_btn->setObjectName(QStringLiteral("mute"));
    _mute_btn->setFixedSize(55, 55);
    _mute_btn->setCursor(Qt::PointingHandCursor);
    _mute_btn->setIcon(QIcon(QStringLiteral(":/res/mute_on.png")));
    _mute_btn->setIconSize(QSize(28, 28));
    auto* mute_text = new QLabel(QStringLiteral("麦克风已开"), mute_widget);
    mute_text->setAlignment(Qt::AlignHCenter);
    mute_text->setStyleSheet(QStringLiteral("color: white; font-size: 12px;"));
    _mute_text = mute_text;
    mute_layout->addWidget(_mute_btn, 0, Qt::AlignHCenter);
    mute_layout->addWidget(mute_text, 0, Qt::AlignHCenter);

    // 扬声器按钮 + 下面文字
    auto* speaker_widget = new QWidget(_talk_btns);
    auto* speaker_layout = new QVBoxLayout(speaker_widget);
    speaker_layout->setContentsMargins(0, 0, 0, 0);
    speaker_layout->setSpacing(8);
    _speaker_btn = new QPushButton(speaker_widget);
    _speaker_btn->setObjectName(QStringLiteral("speaker"));
    _speaker_btn->setFixedSize(55, 55);
    _speaker_btn->setCursor(Qt::PointingHandCursor);
    _speaker_btn->setIcon(QIcon(QStringLiteral(":/res/speaker_on.png")));
    _speaker_btn->setIconSize(QSize(28, 28));
    auto* speaker_text = new QLabel(QStringLiteral("扬声器已开"), speaker_widget);
    speaker_text->setAlignment(Qt::AlignHCenter);
    speaker_text->setStyleSheet(QStringLiteral("color: white; font-size: 12px;"));
    _speaker_text = speaker_text;
    speaker_layout->addWidget(_speaker_btn, 0, Qt::AlignHCenter);
    speaker_layout->addWidget(speaker_text, 0, Qt::AlignHCenter);

    // 摄像头按钮（视频通话时显示）+ 下面文字
    auto* camera_widget = new QWidget(_talk_btns);
    auto* camera_layout = new QVBoxLayout(camera_widget);
    camera_layout->setContentsMargins(0, 0, 0, 0);
    camera_layout->setSpacing(8);
    _camera_btn = new QPushButton(camera_widget);
    _camera_btn->setObjectName(QStringLiteral("camera"));
    _camera_btn->setFixedSize(55, 55);
    _camera_btn->setCursor(Qt::PointingHandCursor);
    _camera_btn->setIcon(QIcon(QStringLiteral(":/res/camera_on.png")));
    _camera_btn->setIconSize(QSize(28, 28));
    auto* camera_text = new QLabel(QStringLiteral("摄像头已开"), camera_widget);
    camera_text->setAlignment(Qt::AlignHCenter);
    camera_text->setStyleSheet(QStringLiteral("color: white; font-size: 12px;"));
    _camera_text = camera_text;
    camera_layout->addWidget(_camera_btn, 0, Qt::AlignHCenter);
    camera_layout->addWidget(camera_text, 0, Qt::AlignHCenter);
    camera_widget->hide();

    top_row->addStretch();
    top_row->addWidget(mute_widget);
    top_row->addWidget(speaker_widget);
    top_row->addWidget(camera_widget);
    top_row->addStretch();

    // 下面一排：挂断（居中，红色）
    auto* bottom_row = new QHBoxLayout();
    bottom_row->setContentsMargins(0, 0, 0, 0);

    auto* hangup_widget = new QWidget(_talk_btns);
    auto* hangup_layout = new QVBoxLayout(hangup_widget);
    hangup_layout->setContentsMargins(0, 0, 0, 0);
    hangup_layout->setSpacing(8);
    _hangup_btn = new QPushButton(hangup_widget);
    _hangup_btn->setObjectName(QStringLiteral("hangup"));
    _hangup_btn->setFixedSize(55, 55);
    _hangup_btn->setCursor(Qt::PointingHandCursor);
    _hangup_btn->setIcon(QIcon(QStringLiteral(":/res/hangup.png")));
    _hangup_btn->setIconSize(QSize(28, 28));
    auto* hangup_text = new QLabel(QStringLiteral("挂断"), hangup_widget);
    hangup_text->setAlignment(Qt::AlignHCenter);
    hangup_text->setStyleSheet(QStringLiteral("color: white; font-size: 12px;"));
    _hangup_text = hangup_text;
    hangup_layout->addWidget(_hangup_btn, 0, Qt::AlignHCenter);
    hangup_layout->addWidget(hangup_text, 0, Qt::AlignHCenter);

    bottom_row->addStretch();
    bottom_row->addWidget(hangup_widget);
    bottom_row->addStretch();

    talk_main->addLayout(top_row);
    talk_main->addLayout(bottom_row);

    root->addWidget(_talk_btns);

    _talk_btns->hide();

    // ===== 本地预览小窗（盖在右上角，不参与布局）=====
    _local_video = new QLabel(card);
    _local_video->setObjectName(QStringLiteral("localVideo"));
    _local_video->setAlignment(Qt::AlignCenter);
    _local_video->setGeometry(250, 14, 60, 107);  // 9:16 比例
    _local_video->setCursor(Qt::PointingHandCursor);
    _local_video->installEventFilter(this);
    _local_video->hide();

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

    // 麦克风：toggle
    connect(_mute_btn, &QPushButton::clicked, this, [this]() {
        _muted = !_muted;
        _mute_btn->setIcon(QIcon(_muted ? QStringLiteral(":/res/mute_off.png")
                                        : QStringLiteral(":/res/mute_on.png")));
        _mute_btn->setProperty("on", _muted ? "false" : "true");
        _mute_btn->style()->unpolish(_mute_btn);
        _mute_btn->style()->polish(_mute_btn);
        if (_mute_text) {
            _mute_text->setText(_muted ? QStringLiteral("麦克风已关") : QStringLiteral("麦克风已开"));
        }
        emit sig_mute_toggled(_muted);
    });

    // 扬声器：toggle
    connect(_speaker_btn, &QPushButton::clicked, this, [this]() {
        _speaker_on = !_speaker_on;
        _speaker_btn->setIcon(QIcon(_speaker_on ? QStringLiteral(":/res/speaker_on.png")
                                              : QStringLiteral(":/res/speaker_off.png")));
        _speaker_btn->setProperty("on", _speaker_on ? "true" : "false");
        _speaker_btn->style()->unpolish(_speaker_btn);
        _speaker_btn->style()->polish(_speaker_btn);
        if (_speaker_text) {
            _speaker_text->setText(_speaker_on ? QStringLiteral("扬声器已开") : QStringLiteral("扬声器已关"));
        }
        emit sig_speaker_toggled(!_speaker_on);
    });

    // 摄像头开关
    connect(_camera_btn, &QPushButton::clicked, this, [this]() {
        SetCameraOn(!_camera_on);
        emit sig_camera_toggled(_camera_on);
    });

    // 把标题栏和窗口按钮都提到最上面
    if (auto* title_bar = findChild<QWidget*>("titleBar")) {
        title_bar->raise();
    }
    if (_min_btn) _min_btn->raise();
    if (_max_btn) _max_btn->raise();
    if (_close_btn) _close_btn->raise();
}

void CallDialog::ApplyModeLayout()
{
    const bool video = (_mode == 2);
    _avatar_label->setVisible(!video);
    _name_label->setVisible(!video);
    _status_label->setVisible(!video);
    _timer_label->setVisible(!video);

    // 摄像头按钮：视频模式下显示
    if (auto* camera_widget = _camera_btn->parentWidget()) {
        camera_widget->setVisible(video);
    }

    // 视频模式下隐藏挂断文字
    if (_hangup_text) {
        _hangup_text->setVisible(!video);
    }

    if (video) {
        // 视频模式：远端视频铺满整个 card
        if (auto* card = findChild<QWidget*>("card")) {
            if (_remote_video) {
                _remote_video->show();
                _remote_video->setGeometry(0, 0, card->width(), card->height());
                _remote_video->raise();
            }
        }
        // 本地小窗在右上角
        if (_local_video) {
            _local_video->show();
            _local_video->raise();
        }
        // 按钮和标题栏浮在视频上面
        if (auto* title_bar = findChild<QWidget*>("titleBar")) {
            title_bar->raise();
        }
        if (_min_btn) _min_btn->raise();
        if (_max_btn) _max_btn->raise();
        if (_close_btn) _close_btn->raise();
        _talk_btns->raise();
        _call_btns->raise();
    } else {
        // 语音模式：隐藏视频
        if (_remote_video) _remote_video->hide();
        if (_local_video) _local_video->hide();
    }
}

void CallDialog::SetVideoFrame(const QImage& frame, bool is_local)
{
    if (frame.isNull()) {
        return;
    }
    // 根据交换状态决定主窗口显示哪个
    bool main_is_local = _swapped;
    QLabel* main_label = _remote_video;  // 主窗口（铺满）
    QLabel* pip_label = _local_video;    // 小窗（右上角）

    // 未交换：主窗口显示远端，小窗显示本地
    // 已交换：主窗口显示本地，小窗显示远端
    QLabel* target = (is_local == main_is_local) ? main_label : pip_label;

    if (!target || !target->isVisible()) {
        return;
    }
    target->setPixmap(QPixmap::fromImage(frame).scaled(
        target->size(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation));
    if (!is_local) {
        _has_remote_frame = true;
    }
}

void CallDialog::SetCameraOn(bool on)
{
    _camera_on = on;
    _camera_btn->setIcon(QIcon(on ? QStringLiteral(":/res/camera_on.png")
                                  : QStringLiteral(":/res/camera_off.png")));
    _camera_btn->setProperty("on", on ? "true" : "false");
    _camera_btn->style()->unpolish(_camera_btn);
    _camera_btn->style()->polish(_camera_btn);
    if (_camera_text) {
        _camera_text->setText(on ? QStringLiteral("摄像头已开") : QStringLiteral("摄像头已关"));
    }

    // 关闭摄像头时，清空显示本地画面的那个窗口
    if (!on) {
        // 未交换：本地在小窗；已交换：本地在主窗口
        QLabel* local_label = _swapped ? _remote_video : _local_video;
        if (local_label) {
            local_label->setPixmap(QPixmap());
        }
    }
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

    _avatar_label->setText(name.isEmpty() ? QStringLiteral("?") : name.left(1));
    _name_label->setText(name);
    _status_label->setText(mode == 2 ? QStringLiteral("邀请你视频通话…")
                                     : QStringLiteral("邀请你语音通话…"));
    _timer_label->hide();

    _call_btns->show();
    _talk_btns->hide();
    _accept_btn->show();

    ApplyModeLayout();
    ShowCard();
    StartRing();
}

void CallDialog::ShowOutgoing(const QString& name, int mode)
{
    _incoming = false;
    _closed_by_user = false;
    _mode = mode;
    _muted = false;

    _avatar_label->setText(name.isEmpty() ? QStringLiteral("?") : name.left(1));
    _name_label->setText(name);
    _status_label->setText(QStringLiteral("正在呼叫…"));
    _timer_label->hide();

    // 去电时显示通话中按钮布局（麦克风、挂断、扬声器）
    _call_btns->hide();
    _talk_btns->show();

    ApplyModeLayout();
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

    // 初始化按钮图标和状态
    _mute_btn->setIcon(QIcon(_muted ? QStringLiteral(":/res/mute_off.png")
                                    : QStringLiteral(":/res/mute_on.png")));
    _mute_btn->setProperty("on", _muted ? "false" : "true");
    _mute_btn->style()->unpolish(_mute_btn);
    _mute_btn->style()->polish(_mute_btn);

    _speaker_btn->setIcon(QIcon(_speaker_on ? QStringLiteral(":/res/speaker_on.png")
                                          : QStringLiteral(":/res/speaker_off.png")));
    _speaker_btn->setProperty("on", _speaker_on ? "true" : "false");
    _speaker_btn->style()->unpolish(_speaker_btn);
    _speaker_btn->style()->polish(_speaker_btn);

    SetCameraOn(_camera_on);

    ApplyModeLayout();
    // 接通后才可能出现画面，本地小窗先亮起来
    if (_mode == 2) {
        _camera_btn->show();
        _local_video->setVisible(_camera_on);
        _remote_video->setText(QStringLiteral("等待对方画面…"));
    }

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

void CallDialog::SetCallStats(const RtcCallStats& st)
{
    if (_stats_label == nullptr) {
        return;
    }
    if (st.bitrate_kbps <= 0 && st.rtt_ms <= 0) {
        return;   //还没采到第一份数据，保持隐藏
    }

    QStringList parts;
    if (st.bitrate_kbps > 0) {
        parts << QStringLiteral("%1 kbps").arg(st.bitrate_kbps);
    }
    if (st.rtt_ms > 0) {
        parts << QStringLiteral("RTT %1 ms").arg(st.rtt_ms);
    }
    parts << QStringLiteral("丢包 %1%").arg(QString::number(st.loss_rate * 100.0, 'f', 1));
    if (!st.codec.isEmpty()) {
        parts << st.codec;
    }
    if (st.relay_used) {
        parts << QStringLiteral("中继");
    }
    _stats_label->setText(parts.join(QStringLiteral("  ·  ")));
    _stats_label->show();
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

void CallDialog::resizeEvent(QResizeEvent* event)
{
    QDialog::resizeEvent(event);

    // 底层黑色背景铺满整个窗口
    if (auto* bg = findChild<QWidget*>("bg")) {
        bg->setGeometry(0, 0, width(), height());
    }

    // 顶部标题栏铺满整个宽度
    if (auto* title_bar = findChild<QWidget*>("titleBar")) {
        title_bar->setGeometry(0, 0, width(), 40);
    }

    // card 居中，保持 9:16 比例
    const double ratio = 9.0 / 16.0;
    int card_w, card_h;
    if (width() > height() * ratio) {
        card_h = height();
        card_w = static_cast<int>(card_h * ratio);
    } else {
        card_w = width();
        card_h = static_cast<int>(card_w / ratio);
    }
    int card_x = (width() - card_w) / 2;
    int card_y = (height() - card_h) / 2;

    if (auto* card = findChild<QWidget*>("card")) {
        card->setGeometry(card_x, card_y, card_w, card_h);
        // 视频模式下，主视频铺满整个 card
        if (_mode == 2 && _remote_video) {
            _remote_video->setGeometry(0, 0, card_w, card_h);
        }
    }

    // 按钮在外层 bg 上，永远贴窗口右上角（绝对坐标）
    if (_close_btn) {
        _close_btn->setGeometry(width() - 38, 8, 28, 28);
    }
    if (_max_btn) {
        _max_btn->setGeometry(width() - 70, 8, 28, 28);
    }
    if (_min_btn) {
        _min_btn->setGeometry(width() - 100, 8, 28, 28);
    }

    // 本地小窗是 card 的子控件，坐标相对于 card，9:16 比例
    if (_local_video) {
        const int pip_w = 60;
        const int pip_h = static_cast<int>(pip_w * 16.0 / 9.0);
        _local_video->setGeometry(card_w - pip_w - 10, 42, pip_w, pip_h);
    }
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
    QDialog::mousePressEvent(event);
}

void CallDialog::mouseMoveEvent(QMouseEvent* event)
{
    QDialog::mouseMoveEvent(event);
}

void CallDialog::mouseReleaseEvent(QMouseEvent* event)
{
    QDialog::mouseReleaseEvent(event);
}

bool CallDialog::eventFilter(QObject* obj, QEvent* event)
{
    // 点击本地小窗：切换主视频和小窗
    if (obj == _local_video) {
        qInfo() << "local video event:" << event->type();
        if (event->type() == QEvent::MouseButtonRelease) {
            qInfo() << "clicked local video, swapped:" << _swapped;
            _swapped = !_swapped;
            qInfo() << "new swapped:" << _swapped;
            // 清空两个窗口的画面，等下一帧自动刷新
            _remote_video->setPixmap(QPixmap());
            _local_video->setPixmap(QPixmap());
            return true;
        }
    }

    // 标题栏拖拽
    if (event->type() == QEvent::MouseButtonPress) {
        auto* mouseEvent = static_cast<QMouseEvent*>(event);
        if (mouseEvent->button() == Qt::LeftButton) {
            _dragging = true;
            _drag_offset = mouseEvent->globalPos() - frameGeometry().topLeft();
            return true;
        }
    } else if (event->type() == QEvent::MouseMove) {
        auto* mouseEvent = static_cast<QMouseEvent*>(event);
        if (_dragging && (mouseEvent->buttons() & Qt::LeftButton)) {
            move(mouseEvent->globalPos() - _drag_offset);
            return true;
        }
    } else if (event->type() == QEvent::MouseButtonRelease) {
        _dragging = false;
        return true;
    }
    return QDialog::eventFilter(obj, event);
}
