#include "shortcutcfg.h"

#include <QKeyEvent>
#include <QSettings>

namespace {

const char* kKey = "shortcut/send_key";

QString& Cache()
{
    static QString text;
    return text;
}

bool& Loaded()
{
    static bool loaded = false;
    return loaded;
}

QString LoadFromStore()
{
    QSettings s(QStringLiteral("llfcchat"), QStringLiteral("llfcchat"));
    const QString v = s.value(QString::fromLatin1(kKey), QStringLiteral("Enter")).toString();
    return (v == QStringLiteral("Ctrl+Enter")) ? v : QStringLiteral("Enter");
}

}

namespace SendShortcut {

QString KeyText()
{
    if (!Loaded()) {
        Cache() = LoadFromStore();
        Loaded() = true;
    }
    return Cache();
}

void SetKeyText(const QString& text)
{
    Cache() = (text == QStringLiteral("Ctrl+Enter")) ? text : QStringLiteral("Enter");
    Loaded() = true;

    QSettings s(QStringLiteral("llfcchat"), QStringLiteral("llfcchat"));
    s.setValue(QString::fromLatin1(kKey), Cache());
}

bool Match(QKeyEvent* e)
{
    if (e == nullptr) {
        return false;
    }
    if (e->key() != Qt::Key_Return && e->key() != Qt::Key_Enter) {
        return false;
    }

    const bool ctrl = e->modifiers().testFlag(Qt::ControlModifier);
    const bool shift = e->modifiers().testFlag(Qt::ShiftModifier);
    const bool alt = e->modifiers().testFlag(Qt::AltModifier);

    if (KeyText() == QStringLiteral("Ctrl+Enter")) {
        return ctrl;
    }

    // Enter 模式：Shift / Ctrl / Alt 组合留给换行等默认行为
    return !ctrl && !shift && !alt;
}

}