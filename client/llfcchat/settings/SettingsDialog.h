#ifndef SETTINGSDIALOG_H
#define SETTINGSDIALOG_H

#include <QDialog>

class QListWidget;
class QStackedWidget;

// 设置弹窗：左侧分页（账号与存储 / 快捷键 / 关于 llfcchat），右侧内容
class SettingsDialog : public QDialog
{
    Q_OBJECT
public:
    explicit SettingsDialog(QWidget* parent = nullptr);

private:
    QWidget* WrapPage(QWidget* content);
    QWidget* BuildAccountPage();
    QWidget* BuildShortcutPage();
    QWidget* BuildAboutPage();

    QListWidget* _nav = nullptr;
    QStackedWidget* _stack = nullptr;
};

#endif // SETTINGSDIALOG_H