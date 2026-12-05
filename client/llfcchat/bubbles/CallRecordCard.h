#ifndef CALLRECORDCARD_H
#define CALLRECORDCARD_H

#include "BubbleFrame.h"
#include <QString>

class QLabel;

// 通话记录气泡（P4，微信样式）
//
// 继承 BubbleFrame，由 ChatItemBase 包一层：
//   头像 + 名字 + 气泡 + 左右方向，全部复用普通消息那套。
// 气泡内是「电话图标 + 通话时长 / 未接来电」。
class CallRecordCard : public BubbleFrame
{
    Q_OBJECT
public:
    explicit CallRecordCard(ChatRole role, const QString& content, QWidget* parent = nullptr);

private:
    QLabel* _icon_label = nullptr;
    QLabel* _text_label = nullptr;
};

#endif // CALLRECORDCARD_H
