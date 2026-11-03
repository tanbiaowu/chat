#ifndef CALLDIALOG_H
#define CALLDIALOG_H

#include <QDialog>
#include <QTimer>

class QLabel;
class QPushButton;

// 通话弹窗：来电、去电、已接通、已结束都复用这一个窗口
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

signals:
    void sig_accepted();
    void sig_declined();

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void SetupUi();
    void ShowCard();

    QLabel* _avatar_label = nullptr;
    QLabel* _name_label = nullptr;
    QLabel* _status_label = nullptr;
    QPushButton* _accept_btn = nullptr;
    QPushButton* _decline_btn = nullptr;
    QTimer _beep_timer;
    bool _incoming = false;
    bool _closed_by_user = false;
};

#endif // CALLDIALOG_H
