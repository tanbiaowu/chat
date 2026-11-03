#ifndef LOGINDIALOG_H
#define LOGINDIALOG_H

#include <QDialog>
#include "global.h"
#include "loginhistory.h"

namespace Ui {
class LoginDialog;
}

class LoginDialog : public QDialog
{
    Q_OBJECT

public:
    explicit LoginDialog(QWidget *parent = nullptr);
    ~LoginDialog();
private:
    void initHead();
    void initHttpHandlers();
    void showTip(QString str,bool b_ok);
    bool checkUserValid();
    bool checkPwdValid();
    Ui::LoginDialog *ui;
    QMap<ReqId, std::function<void(const QJsonObject&)>> _handlers;
    bool enableBtn(bool);
    QMap<TipErr, QString> _tip_errs;
    void AddTipErr(TipErr te,QString tips);
    void DelTipErr(TipErr te);
    std::shared_ptr<ServerInfo> _si;
    // 登录账号历史记录（SQLite 小型数据库）
    LoginHistory _login_history;
    // 最近一次登录尝试的账号/密码（登录成功回包里用于记录历史）
    QString _last_email;
    QString _last_pwd;
    // 根据数据库刷新账号下拉框
    void reloadAccountCombo();
private slots:
    void slot_forget_pwd();
    void on_login_btn_clicked();
    void slot_login_mod_finish(ReqId id, QString res, ErrorCodes err);
    void slot_tcp_con_finish(bool bsuccess);
    void slot_login_failed(int);
    void slot_res_con_finish(bool bsuccess);
signals:
    void switchRegister();
    void switchReset();
    void sig_connect_tcp(std::shared_ptr<ServerInfo>);
    void sig_connect_res_server(std::shared_ptr<ServerInfo>);
    void sig_test();
};

#endif // LOGINDIALOG_H
