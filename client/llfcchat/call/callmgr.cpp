#include "callmgr.h"
#include "calldialog.h"
#include "global.h"
#include "irtcengine.h"
#include "rtcengine.h"
#include "tcpmgr.h"

#include <QDateTime>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>

CallMgr::~CallMgr()
{
    StopMedia();
}

void CallMgr::EnsureRtcEngine()
{
    if (_rtc) {
        return;
    }
    if (!RtcEngineAvailable()) {
        qWarning() << "rtc engine not available, call keeps signalling only:"
                   << RtcEngineBuildInfo();
        return;
    }

    _rtc = CreateInProcessEngine();
    if (!_rtc) {
        return;
    }
    qInfo() << "rtc engine ready:" << _rtc->Version();

    // 引擎回调都在 Qt 主线程（RtcEngineBridge 已转投），可直接发信令/改 UI
    _rtc->on_local_sdp = [this](const QString& type, const QString& sdp) {
        if (_state != State::Connecting && _state != State::Connected) {
            return;
        }
        QJsonObject obj;
        obj["action"] = QStringLiteral("sdp");
        obj["call_id"] = _call_id;
        obj["type"] = type;
        obj["sdp"] = sdp;
        SendSignal(obj);
        qInfo() << "local sdp sent, type:" << type << "bytes:" << sdp.size();

        if (type == QLatin1String("offer")) {
            _offer_sent = true;
        }
    };

    _rtc->on_ice = [this](const RtcIceCandidate& c) {
        if (_state != State::Connecting && _state != State::Connected) {
            return;
        }
        QJsonObject obj;
        obj["action"] = QStringLiteral("ice");
        obj["call_id"] = _call_id;
        obj["candidate"] = c.candidate;
        obj["sdp_mid"] = c.sdp_mid;
        obj["sdp_mline_index"] = c.sdp_mline_index;
        SendSignal(obj);
    };

    _rtc->on_state = [this](RtcState s) {
        qInfo() << "rtc state:" << int(s);
        if (s == RtcState::Connected) {
            if (_state == State::Connecting) {
                SetState(State::Connected);
                if (_dialog) {
                    _dialog->ShowConnected();
                }
            }
        }
        else if (s == RtcState::Failed) {
            if (_dialog) {
                _dialog->ShowEnded(QStringLiteral("媒体连接失败"));
            }
            DeclineCall();
        }
    };

    _rtc->on_error = [this](int code, const QString& msg) {
        qWarning() << "rtc error:" << code << msg;
        if (_dialog && (_state == State::Connecting || _state == State::Connected)) {
            _dialog->ShowEnded(QStringLiteral("媒体错误 %1").arg(code));
        }
    };

    // 视频帧：本地预览进右上角小窗，远端画面铺主区域
    _rtc->on_video_frame = [this](const QImage& img, bool is_local) {
        if (_dialog && _state != State::Ended) {
            _dialog->SetVideoFrame(img, is_local);
        }
    };

    // P5：质量数据（码率/RTT/丢包/编码），每秒一次，只在通话中刷新
    _rtc->on_stats = [this](const RtcCallStats& st) {
        if (_dialog && _state == State::Connected) {
            _dialog->SetCallStats(st);
        }
    };
}

void CallMgr::StartMedia(const QJsonArray& ice_servers)
{
    if (_rtc_started) {
        return;
    }
    EnsureRtcEngine();
    if (!_rtc) {
        return;
    }

    QList<RtcIceServerCfg> servers;
    for (const QJsonValue& v : ice_servers) {
        if (!v.isObject()) {
            continue;
        }
        const QJsonObject o = v.toObject();
        RtcIceServerCfg cfg;
        const QJsonValue urls = o.value(QStringLiteral("urls"));
        if (urls.isArray()) {
            for (const QJsonValue& u : urls.toArray()) {
                cfg.urls << u.toString();
            }
        }
        else {
            cfg.urls << urls.toString();
        }
        cfg.username = o.value(QStringLiteral("username")).toString();
        cfg.credential = o.value(QStringLiteral("credential")).toString();
        if (!cfg.urls.isEmpty()) {
            servers.append(cfg);
        }
    }

    const CallMediaMode mode = (_mode == 2) ? CallMediaMode::Video : CallMediaMode::Audio;
    // 语音：64kbps 够 opus 单声道用；视频：500kbps 保证流畅
    const int bitrate = (_mode == 2) ? 500 : 64;
    const bool ok = _rtc->Start(mode, bitrate, servers);
    _rtc_started = ok;
    if (!ok) {
        qWarning() << "rtc start failed";
        return;
    }
    qInfo() << "rtc started, mode:" << _mode << "ice servers:" << servers.size();
}

void CallMgr::StopMedia()
{
    if (_rtc && _rtc_started) {
        _rtc->Stop();
    }
    _rtc_started = false;
    _offer_sent = false;
}

CallMgr::CallMgr()
{
    _ring_timer.setSingleShot(true);
    _ring_timer.setInterval(35 * 1000);
    connect(&_ring_timer, &QTimer::timeout, this, &CallMgr::OnRingTimeout);

    // TcpMgr 收包在 TCP 线程，这里用自动连接，Qt 会排队到主线程执行
    connect(TcpMgr::GetInstance().get(), &TcpMgr::sig_call_signal,
            this, &CallMgr::OnCallSignal);
}

void CallMgr::StartCall(int peer_uid, int mode, int thread_id)
{
    if (_state != State::Idle) {
        qDebug() << "call rejected locally, busy state:" << int(_state);
        return;
    }
    if (peer_uid <= 0) {
        return;
    }

    _peer_uid = peer_uid;
    _mode = (mode == 2 ? 2 : 1);
    _thread_id = thread_id;
    _call_id.clear();

    QJsonObject obj;
    obj["action"] = QStringLiteral("invite");
    obj["peer_uid"] = peer_uid;
    obj["mode"] = _mode;
    obj["thread_id"] = thread_id;
    obj["ts"] = static_cast<qint64>(QDateTime::currentSecsSinceEpoch());

    SetState(State::OutgoingCalling);
    SendSignal(obj);
    _ring_timer.start();

    ShowDialog(QStringLiteral("用户 %1").arg(peer_uid), false);
}

void CallMgr::AcceptCall()
{
    if (_state != State::IncomingRing) {
        return;
    }

    _ring_timer.stop();
    if (_dialog) {
        _dialog->StopRing();   // 点接听立即停来电铃声
    }

    QJsonObject obj;
    obj["action"] = QStringLiteral("accept");
    obj["call_id"] = _call_id;
    SendSignal(obj);

    SetState(State::Connecting);
    if (_dialog) {
        _dialog->SetStatus(QStringLiteral("正在建立连接…"));
    }

    // 被叫：accept 已发出，媒体在本地就绪，等主叫的 offer 到了自动回 answer
    StartMedia(QJsonArray());
}

void CallMgr::DeclineCall()
{
    if (_state == State::Idle || _state == State::Ended) {
        return;
    }

    QJsonObject obj;
    if (_state == State::IncomingRing) {
        obj["action"] = QStringLiteral("reject");
    }
    else if (_state == State::OutgoingCalling || _state == State::OutgoingRinging) {
        obj["action"] = QStringLiteral("cancel");
    }
    else {
        obj["action"] = QStringLiteral("hangup");
    }
    obj["call_id"] = _call_id;
    SendSignal(obj);

    StopMedia();
    _ring_timer.stop();
    SetState(State::Ended);
    CloseDialog();

    QTimer::singleShot(300, this, &CallMgr::ResetCall);
}

void CallMgr::OnCallSignal(const QJsonObject& msg)
{
    const QString action = msg.value(QStringLiteral("action")).toString();

    // 带 error 字段的是 rsp
    if (msg.contains(QStringLiteral("error"))) {
        const int err = msg.value(QStringLiteral("error")).toInt();

        if (action == QStringLiteral("invite")) {
            if (err != 0) {
                _ring_timer.stop();
                SetState(State::Ended);
                if (_dialog) {
                    _dialog->ShowEnded(QStringLiteral("呼叫失败（错误码 %1）").arg(err));
                }
                QTimer::singleShot(1500, this, &CallMgr::ResetCall);
                return;
            }

            _call_id = msg.value(QStringLiteral("call_id")).toString();
            _ice_servers = msg.value(QStringLiteral("ice_servers")).toArray();
            qInfo() << "call invited ok, call_id:" << _call_id
                    << "ice servers:" << _ice_servers.size();
            return;
        }

        if (action == QStringLiteral("accept") && err == 0 && _state == State::Connecting) {
            // 这是被叫端：accept 请求的 rsp 回来了。媒体已经在 AcceptCall() 里 StartMedia 过了，
            // 这里只更新状态，等主叫的 offer 到了自动回 answer。
            SetState(State::Connected);
            if (_dialog) {
                _dialog->ShowConnected();
            }
            qInfo() << "call accepted by us, call_id:" << _call_id;
            return;
        }

        if (err != 0 && _state != State::Ended) {
            qDebug() << "call signal error, action:" << action << "err:" << err;
        }
        return;
    }

    if (action == QStringLiteral("invite")) {
        if (_state != State::Idle) {
            // 已在通话中，直接回忙
            QJsonObject busy;
            busy["action"] = QStringLiteral("reject");
            busy["call_id"] = msg.value(QStringLiteral("call_id")).toString();
            SendSignal(busy);
            return;
        }

        _call_id = msg.value(QStringLiteral("call_id")).toString();
        _peer_uid = msg.value(QStringLiteral("from_uid")).toInt();
        _mode = msg.value(QStringLiteral("mode")).toInt();
        _thread_id = msg.value(QStringLiteral("thread_id")).toInt();

        qInfo() << "incoming call, call_id:" << _call_id
                << "from:" << _peer_uid << "mode:" << _mode;

        SetState(State::IncomingRing);
        _ring_timer.start();

        QString name = msg.value(QStringLiteral("from_name")).toString();
        if (name.isEmpty()) {
            name = QStringLiteral("用户 %1").arg(_peer_uid);
        }
        ShowDialog(name, true);
        return;
    }

    if (action == QStringLiteral("accept")) {
        if (_state == State::OutgoingCalling || _state == State::OutgoingRinging) {
            _ring_timer.stop();
            SetState(State::Connected);
            if (_dialog) {
                _dialog->ShowConnected();
            }
            qInfo() << "call connected, call_id:" << _call_id;
            StartMedia(_ice_servers);
            if (_rtc && _rtc_started) {
                _rtc->CreateOffer();
            }
        }
        return;
    }

    if (action == QStringLiteral("hangup")) {
        if (_state == State::Ended) {
            return;
        }

        _ring_timer.stop();
        StopMedia();
        SetState(State::Ended);

        if (_dialog) {
            _dialog->hide();
        }
        qInfo() << "call ended, call_id:" << _call_id;

        QTimer::singleShot(500, this, &CallMgr::ResetCall);
        return;
    }

    if (action == QStringLiteral("sdp")) {
        const QString type = msg.value(QStringLiteral("type")).toString();
        const QString sdp = msg.value(QStringLiteral("sdp")).toString();
        if (sdp.isEmpty()) {
            return;
        }
        // 媒体没起来时也要保证能应答：收到 offer 才建引擎
        if (!_rtc_started) {
            StartMedia(QJsonArray());
        }
        if (!_rtc) {
            qWarning() << "sdp received but rtc engine unavailable";
            return;
        }
        qInfo() << "remote sdp received, type:" << type << "bytes:" << sdp.size();
        _rtc->SetRemoteSdp(type, sdp);
        return;
    }

    if (action == QStringLiteral("ice")) {
        if (!_rtc) {
            return;
        }
        RtcIceCandidate c;
        c.candidate = msg.value(QStringLiteral("candidate")).toString();
        c.sdp_mid = msg.value(QStringLiteral("sdp_mid")).toString();
        c.sdp_mline_index = msg.value(QStringLiteral("sdp_mline_index")).toInt();
        if (c.candidate.isEmpty()) {
            return;
        }
        _rtc->AddIceCandidate(c);
        return;
    }

    qDebug() << "unknown call action:" << action;
}

void CallMgr::OnRingTimeout()
{
    if (_state == State::Idle || _state == State::Ended) {
        return;
    }

    const bool outgoing = (_state == State::OutgoingCalling || _state == State::OutgoingRinging);

    QJsonObject obj;
    obj["action"] = outgoing ? QStringLiteral("cancel") : QStringLiteral("reject");
    obj["call_id"] = _call_id;
    SendSignal(obj);

    StopMedia();
    SetState(State::Ended);
    if (outgoing && _dialog) {
        _dialog->ShowEnded(QStringLiteral("无人接听"));
    }
    else {
        CloseDialog();
    }

    QTimer::singleShot(1500, this, &CallMgr::ResetCall);
}

void CallMgr::SetState(State s)
{
    if (_state == s) {
        return;
    }
    _state = s;
    emit sig_state_changed(static_cast<int>(s));
}

void CallMgr::SendSignal(const QJsonObject& obj)
{
    TcpMgr::GetInstance()->SendData(ID_CALL_SIGNAL_REQ,
                                    QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

void CallMgr::ShowDialog(const QString& name, bool incoming)
{
    if (!_dialog) {
        _dialog = new CallDialog();
        connect(_dialog, &CallDialog::sig_accepted, this, &CallMgr::AcceptCall);
        connect(_dialog, &CallDialog::sig_declined, this, &CallMgr::DeclineCall);
        connect(_dialog, &CallDialog::sig_camera_toggled, this, [this](bool on) {
            if (_rtc) {
                _rtc->SetCameraEnabled(on);
            }
        });
        connect(_dialog, &CallDialog::sig_mute_toggled, this, [this](bool muted) {
            if (_rtc) {
                _rtc->SetMute(muted);
            }
        });
        connect(_dialog, &CallDialog::sig_speaker_toggled, this, [this](bool muted) {
            if (_rtc) {
                _rtc->SetSpeakerMute(muted);
            }
        });
    }

    if (incoming) {
        _dialog->ShowIncoming(name, _mode);
    }
    else {
        _dialog->ShowOutgoing(name, _mode);
    }
}

void CallMgr::CloseDialog()
{
    if (!_dialog) {
        return;
    }
    _dialog->hide();
    _dialog->deleteLater();
    _dialog = nullptr;
}

void CallMgr::ResetCall()
{
    StopMedia();
    CloseDialog();
    _call_id.clear();
    _peer_uid = 0;
    _mode = 1;
    _thread_id = 0;
    _ice_servers = QJsonArray();
    SetState(State::Idle);
}

QString CallMgr::ReasonText(int reason) const
{
    switch (reason) {
    case 1: return QStringLiteral("通话已结束");
    case 2: return QStringLiteral("对方已挂断");
    case 3: return QStringLiteral("对方已拒绝");
    case 4: return QStringLiteral("无人接听");
    case 5: return QStringLiteral("对方忙线中");
    case 6: return QStringLiteral("对方已取消");
    case 7: return QStringLiteral("通话中断");
    default: return QStringLiteral("通话异常结束");
    }
}
