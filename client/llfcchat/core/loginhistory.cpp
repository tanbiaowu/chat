#include "loginhistory.h"
#include "global.h"
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlError>
#include <QCoreApplication>
#include <QDir>
#include <QDateTime>
#include <QDebug>

static const char* kLoginHistoryConn = "login_history_conn";

LoginHistory::LoginHistory()
{
    // 确保插件搜索路径包含 exe 目录下的 plugins（SQLite 驱动插件），
    // 这样即使部署到无 Qt 环境的机器也能加载 qsqlite 驱动
    QCoreApplication::addLibraryPath(QCoreApplication::applicationDirPath() + "/plugins");
    m_dbPath = QCoreApplication::applicationDirPath() + "/llfcchat.db";
    qDebug() << "[LoginHistory] db path:" << m_dbPath;
    qDebug() << "[LoginHistory] library paths:" << QCoreApplication::libraryPaths();
    qDebug() << "[LoginHistory] available drivers:" << QSqlDatabase::drivers();
    openDb();
    createTable();
}

LoginHistory::~LoginHistory()
{
    QSqlDatabase db = QSqlDatabase::database(kLoginHistoryConn, false);
    if (db.isValid() && db.isOpen()) {
        db.close();
        qDebug() << "[LoginHistory] db closed";
    }
}

void LoginHistory::openDb()
{
    QSqlDatabase db;
    if (QSqlDatabase::contains(kLoginHistoryConn)) {
        // 连接可能已被上一个 LoginDialog 实例析构时关闭，重新打开即可
        db = QSqlDatabase::database(kLoginHistoryConn);
        qDebug() << "[LoginHistory] reuse existing connection";
    } else {
        db = QSqlDatabase::addDatabase("QSQLITE", kLoginHistoryConn);
        db.setDatabaseName(m_dbPath);
    }

    if (!db.isOpen() && !db.open()) {
        qWarning() << "[LoginHistory] Failed to open db:" << db.lastError().text();
        return;
    }
    qDebug() << "[LoginHistory] db opened ok, isValid=" << db.isValid() << " isOpen=" << db.isOpen();
}

void LoginHistory::createTable()
{
    QSqlDatabase db = QSqlDatabase::database(kLoginHistoryConn);
    if (!db.isOpen()) {
        qWarning() << "[LoginHistory] createTable skipped: db not open";
        return;
    }

    QSqlQuery query(db);
    bool ok = query.exec("CREATE TABLE IF NOT EXISTS login_history ("
                         "email TEXT PRIMARY KEY,"
                         "password TEXT,"
                         "last_login_time TEXT NOT NULL)");
    if (!ok) {
        qWarning() << "[LoginHistory] Failed to create login_history table:" << query.lastError().text();
        return;
    }

    // 兼容旧库：早期版本的表没有 password 列，检测到则 ALTER 补上
    bool hasPasswordCol = false;
    QSqlQuery pragma(db);
    if (pragma.exec("PRAGMA table_info(login_history)")) {
        while (pragma.next()) {
            if (pragma.value(1).toString() == "password") {
                hasPasswordCol = true;
                break;
            }
        }
    }
    if (!hasPasswordCol) {
        QSqlQuery alter(db);
        if (alter.exec("ALTER TABLE login_history ADD COLUMN password TEXT")) {
            qDebug() << "[LoginHistory] added password column to existing table";
        } else {
            qWarning() << "[LoginHistory] failed to add password column:" << alter.lastError().text();
        }
    }
    qDebug() << "[LoginHistory] login_history table ready, passwordCol=" << hasPasswordCol;
}

bool LoginHistory::addAccount(const QString& email, const QString& password)
{
    QString trimmed = email.trimmed();
    qDebug() << "[LoginHistory] addAccount called, email=" << trimmed
             << " pwdLen=" << password.length();
    if (trimmed.isEmpty()) {
        qDebug() << "[LoginHistory] addAccount skipped: empty email";
        return false;
    }

    QSqlDatabase db = QSqlDatabase::database(kLoginHistoryConn);
    if (!db.isOpen()) {
        qWarning() << "[LoginHistory] addAccount failed: db not open";
        return false;
    }

    QSqlQuery query(db);
    query.prepare("INSERT OR REPLACE INTO login_history (email, password, last_login_time) VALUES (?, ?, ?)");
    query.addBindValue(trimmed);
    query.addBindValue(xorString(password)); // 混淆存储，非明文
    query.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODate));
    if (!query.exec()) {
        qWarning() << "[LoginHistory] addAccount exec failed:" << query.lastError().text();
        return false;
    }
    qDebug() << "[LoginHistory] addAccount ok:" << trimmed;
    return true;
}

QList<AccountInfo> LoginHistory::accounts() const
{
    QList<AccountInfo> result;
    QSqlDatabase db = QSqlDatabase::database(kLoginHistoryConn);
    if (!db.isOpen()) {
        qWarning() << "[LoginHistory] accounts() failed: db not open";
        return result;
    }

    QSqlQuery query(db);
    if (!query.exec("SELECT email, password FROM login_history ORDER BY last_login_time DESC")) {
        qWarning() << "[LoginHistory] Failed to query accounts:" << query.lastError().text();
        return result;
    }

    while (query.next()) {
        AccountInfo info;
        info.email = query.value(0).toString();
        info.password = xorString(query.value(1).toString()); // 还原密码
        result.append(info);
    }
    qDebug() << "[LoginHistory] accounts() count=" << result.size();
    return result;
}
