#ifndef LOGINHISTORY_H
#define LOGINHISTORY_H

#include <QString>
#include <QList>

/**
 * @brief LoginHistory 登录账号历史记录管理类
 *
 * 使用 SQLite 小型数据库（Qt 自带 QSQLITE 驱动）记录本机登录过的账号和密码，
 * 数据库文件位于程序运行目录下的 llfcchat.db。
 * 密码使用 xorString 混淆后存储（与登录请求同一混淆函数），非明文。
 */
struct AccountInfo {
    QString email;
    QString password;
};

class LoginHistory
{
public:
    LoginHistory();
    ~LoginHistory();

    // 记录一个登录成功的账号（含密码），已存在则刷新密码与最近登录时间
    bool addAccount(const QString& email, const QString& password);

    // 获取所有登录过的账号（含还原后的密码），按最近登录时间倒序排列
    QList<AccountInfo> accounts() const;

private:
    void openDb();
    void createTable();

    QString m_dbPath;
};

#endif // LOGINHISTORY_H
