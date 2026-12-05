#ifndef SHORTCUTKEYEDIT_H
#define SHORTCUTKEYEDIT_H

#include <QWidget>

// 快捷键键位框：显示当前键位，点击弹出候选（Enter / Ctrl + Enter）
class ShortcutKeyEdit : public QWidget
{
    Q_OBJECT
public:
    explicit ShortcutKeyEdit(QWidget* parent = nullptr);

    QString KeyText() const { return _text; }

signals:
    void sig_key_changed(const QString& text);

protected:
    void paintEvent(QPaintEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void enterEvent(QEvent* e) override;
    void leaveEvent(QEvent* e) override;

private:
    void ShowPopup();
    void Reload();

    QString _text;
    bool _hover = false;
};

#endif // SHORTCUTKEYEDIT_H