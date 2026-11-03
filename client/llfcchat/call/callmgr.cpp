#include "callmgr.h"
#include "calldialog.h"
#include "global.h"
#include "tcpmgr.h"

#include <QDateTime>
#include <QDebug>
#include <QJsonDocument>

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
            qInfo() << "call invited ok, call_id:" << _call_id;
            return;
        }

        if (action == QStringLiteral("accept") && err == 0 && _state == State::Connecting) {
            SetState(State::Connected);
            if (_dialog) {
                _dialog->ShowConnected();
            }
            qInfo() << "call connected, call_id:" << _call_id;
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
        }
        return;
    }

    if (action == QStringLiteral("hangup")) {
        if (_state == State::Ended) {
            return;
        }

        const int reason = msg.value(QStringLiteral("reason")).toInt();
        _ring_timer.stop();
        SetState(State::Ended);

        if (_dialog) {
            _dialog->ShowEnded(ReasonText(reason));
        }
        qInfo() << "call ended, call_id:" << _call_id << "reason:" << reason;

        QTimer::singleShot(1500, this, &CallMgr::ResetCall);
        return;
    }

    if (action == QStringLiteral("sdp") || action == QStringLiteral("ice")) {
        // P2 接入 RtcEngine 后在这里喂给 PeerConnection
        qDebug() << "media signal ignored in P0, action:" << action;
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
    CloseDialog();
    _call_id.clear();
    _peer_uid = 0;
    _mode = 1;
    _thread_id = 0;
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
