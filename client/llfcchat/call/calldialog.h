#ifndef CALLDIALOG_H
#define CALLDIALOG_H

#include <QDialog>
#include <QElapsedTimer>
#include <QSoundEffect>
#include <QTimer>

class QLabel;
class QPushButton;
class QWidget;

// 通话弹窗（微信风格）：来电 / 去电 / 通话中 / 已结束 复用同一个窗口
class CallDialog : public QDialog
{
    Q_OBJECT
public:
    explicit CallDialog(QWidget* parent = nullptr);
    ~CallDialog();

    void ShowIncoming(const QString& name, int mode);
    void ShowOutgoing(const QString& name, int mode);
    void SetStatus(const QString& text);
    void ShowConnected();
    void ShowEnded(const QString& text);
    void StopRing();   // 接听/取消时立即停来电铃声

signals:
    void sig_accepted();
    void sig_declined();

protected:
    void closeEvent(QCloseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    void SetupUi();
    void ShowCard();
    void StartRing();
    void PlayConnectedTone();
    void UpdateClock();

    QLabel* _title_label = nullptr;      // 顶部：语音通话 / 视频通话
    QLabel* _avatar_label = nullptr;     // 圆形头像（首字母）
    QLabel* _name_label = nullptr;       // 对方名字
    QLabel* _status_label = nullptr;     // 状态文字
    QLabel* _timer_label = nullptr;      // 通话计时 mm:ss
    QWidget* _call_btns = nullptr;       // 来电/去电按钮行
    QWidget* _talk_btns = nullptr;       // 通话中按钮行
    QPushButton* _accept_btn = nullptr;  // 接听（绿）
    QPushButton* _decline_btn = nullptr; // 拒绝/取消（红，来电/去电行）
    QPushButton* _hangup_btn = nullptr;  // 挂断（红，通话中行）
    QPushButton* _mute_btn = nullptr;    // 静音（P2 媒体接入后生效）
    QPushButton* _speaker_btn = nullptr; // 免提（P2 媒体接入后生效）

    QSoundEffect _ring_effect;           // 来电铃声（循环）
    QSoundEffect _connected_effect;      // 接通提示音
    QTimer _clock_timer;                 // 通话计时刷新
    QElapsedTimer _call_elapsed;         // 通话已用时长

    QPoint _drag_offset;
    bool _dragging = false;
    bool _incoming = false;
    bool _closed_by_user = false;
    int _mode = 1;
};

#endif // CALLDIALOG_H
