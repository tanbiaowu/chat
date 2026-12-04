#ifndef CALLDIALOG_H
#define CALLDIALOG_H

#include <QDialog>
#include <QElapsedTimer>
#include <QImage>
#include <QSoundEffect>
#include <QTimer>
#include "irtcengine.h"

class QLabel;
class QPushButton;
class QWidget;

// 通话弹窗（微信风格）：来电 / 去电 / 通话中 / 已结束 复用同一个窗口
// 视频通话时上方铺远端画面，右上角小窗显示本地预览。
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

    // 视频：is_local=true 是本端摄像头预览，false 是对方画面
    void SetVideoFrame(const QImage& frame, bool is_local);
    void SetCameraOn(bool on);
    bool CameraOn() const { return _camera_on; }

    //通话质量：码率 / RTT / 丢包 / 编码（P5）
    void SetCallStats(const RtcCallStats& st);

signals:
    void sig_accepted();
    void sig_declined();
    void sig_camera_toggled(bool on);
    void sig_mute_toggled(bool muted);   // true=已静音（对方听不到自己）
    void sig_speaker_toggled(bool muted); // true=已静音（自己听不到对方）

protected:
    void closeEvent(QCloseEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    bool eventFilter(QObject* obj, QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    void SetupUi();
    void ShowCard();
    void StartRing();
    void PlayConnectedTone();
    void UpdateClock();
    void ApplyModeLayout();

    QLabel* _title_label = nullptr;      // 顶部：语音通话 / 视频通话
    QLabel* _avatar_label = nullptr;     // 圆形头像（首字母）
    QLabel* _name_label = nullptr;       // 对方名字
    QLabel* _status_label = nullptr;     // 状态文字
    QLabel* _timer_label = nullptr;      // 通话计时 mm:ss
    QLabel* _stats_label = nullptr;      // 通话质量（P5）
    QLabel* _remote_video = nullptr;     // 远端画面（视频模式铺满）
    QLabel* _local_video = nullptr;      // 本地预览小窗（右上角）
    bool _swapped = false;               // 主视频和小窗是否交换了
    QWidget* _call_btns = nullptr;       // 来电/去电按钮行
    QWidget* _talk_btns = nullptr;       // 通话中按钮行
    QPushButton* _accept_btn = nullptr;  // 接听（绿）
    QPushButton* _decline_btn = nullptr; // 拒绝/取消（红，来电/去电行）
    QPushButton* _hangup_btn = nullptr;  // 挂断（红，通话中行）
    QPushButton* _mute_btn = nullptr;    // 麦克风
    QPushButton* _speaker_btn = nullptr; // 扬声器
    QPushButton* _camera_btn = nullptr;  // 摄像头开关（仅视频通话显示）
    QLabel* _mute_text = nullptr;        // 麦克风文字
    QLabel* _speaker_text = nullptr;     // 扬声器文字
    QLabel* _camera_text = nullptr;      // 摄像头文字
    QLabel* _hangup_text = nullptr;      // 挂断文字
    QPushButton* _min_btn = nullptr;     // 最小化
    QPushButton* _max_btn = nullptr;    // 全屏/最大化
    QPushButton* _close_btn = nullptr;   // 关闭

    QSoundEffect _ring_effect;           // 来电铃声（循环）
    QSoundEffect _connected_effect;      // 接通提示音
    QTimer _clock_timer;                 // 通话计时刷新
    QElapsedTimer _call_elapsed;         // 通话已用时长

    QPoint _drag_offset;
    bool _dragging = false;
    bool _incoming = false;
    bool _closed_by_user = false;
    bool _camera_on = true;
    bool _muted = false;
    bool _speaker_on = true;   // 扬声器默认开
    bool _has_remote_frame = false;
    int _mode = 1;
};

#endif // CALLDIALOG_H
