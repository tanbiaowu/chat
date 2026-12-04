#ifndef CALLRECORDCARD_H
#define CALLRECORDCARD_H

#include <QString>
#include <QWidget>

class QLabel;

// 通话记录卡片（P4）
//
// 聊天窗口里居中显示的一条灰底胶囊，不套左右气泡、不带头像：
//   语音通话 · 通话时长 02:31
//   视频通话 · 未接来电
//
// content 是服务端随消息落库的 JSON：
//   {"call":1,"mode":2,"duration":151,"reason":1,"answered":1,"from_uid":..,"to_uid":..}
// 展示文案统一由 global.h 的 CallRecordDisplayText() 决定，和会话列表预览保持一致。
class CallRecordCard : public QWidget
{
    Q_OBJECT
public:
    explicit CallRecordCard(const QString& content, QWidget* parent = nullptr);

    QString DisplayText() const { return _text; }

private:
    QLabel* _label = nullptr;
    QString _text;
};

#endif // CALLRECORDCARD_H
