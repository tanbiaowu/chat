#include "ShortcutKeyEdit.h"

#include <QAction>
#include <QFont>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>

#include "shortcutcfg.h"

ShortcutKeyEdit::ShortcutKeyEdit(QWidget* parent)
    : QWidget(parent)
{
    setFixedSize(130, 28);
    setCursor(Qt::PointingHandCursor);
    setToolTip(QStringLiteral("点击选择发送快捷键"));
    Reload();
}

void ShortcutKeyEdit::Reload()
{
    _text = SendShortcut::KeyText();
    update();
}

void ShortcutKeyEdit::paintEvent(QPaintEvent* e)
{
    Q_UNUSED(e)

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);

    QColor border(0xE5, 0xE5, 0xE5);
    if (_hover) {
        border = QColor(0x07, 0xC1, 0x60);
    }

    QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    p.setPen(QPen(border, 1));
    p.setBrush(QColor(Qt::white));
    p.drawRoundedRect(box, 4, 4);

    QFont f(QStringLiteral("Microsoft YaHei"));
    f.setPointSize(9);
    p.setFont(f);
    p.setPen(QColor(0x1A, 0x1B, 0x1C));
    p.drawText(rect(), Qt::AlignCenter, _text);
}

void ShortcutKeyEdit::mousePressEvent(QMouseEvent* e)
{
    if (e->button() == Qt::LeftButton) {
        ShowPopup();
    }
    QWidget::mousePressEvent(e);
}

void ShortcutKeyEdit::enterEvent(QEvent* e)
{
    _hover = true;
    update();
    QWidget::enterEvent(e);
}

void ShortcutKeyEdit::leaveEvent(QEvent* e)
{
    _hover = false;
    update();
    QWidget::leaveEvent(e);
}

void ShortcutKeyEdit::ShowPopup()
{
    QMenu menu(this);
    menu.setStyleSheet(QStringLiteral(
        "QMenu{background:#FFFFFF;border:1px solid #E5E5E5;border-radius:6px;padding:6px;}"
        "QMenu::item{padding:7px 26px 7px 14px;border-radius:4px;color:#1A1B1C;font-size:12px;}"
        "QMenu::item:selected{background:#07C160;color:#FFFFFF;}"));

    const QString current = SendShortcut::KeyText();
    QAction* aEnter = menu.addAction(
        current == QStringLiteral("Enter") ? QStringLiteral("Enter   ✓") : QStringLiteral("Enter"));
    QAction* aCtrlEnter = menu.addAction(
        current == QStringLiteral("Ctrl+Enter") ? QStringLiteral("Ctrl+Enter   ✓") : QStringLiteral("Ctrl+Enter"));

    QAction* chosen = menu.exec(mapToGlobal(QPoint(0, height() + 4)));
    if (chosen == nullptr) {
        return;
    }

    const QString text = (chosen == aCtrlEnter) ? QStringLiteral("Ctrl+Enter") : QStringLiteral("Enter");
    SendShortcut::SetKeyText(text);
    Reload();
    emit sig_key_changed(text);
}