#ifndef SHORTCUTCFG_H
#define SHORTCUTCFG_H

#include <QString>

class QKeyEvent;

// 发送快捷键配置：Enter 或 Ctrl + Enter
// 存 QSettings("llfcchat","llfcchat") -> shortcut/send_key
namespace SendShortcut {

// 当前发送键，非法值回落为 "Enter"
QString KeyText();

// 只接受 "Enter" / "Ctrl+Enter"，写入配置并立即生效
void SetKeyText(const QString& text);

// 该按键是否应触发发送
bool Match(QKeyEvent* e);

}

#endif // SHORTCUTCFG_H