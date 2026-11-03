#include "mainwindow.h"
#include <QApplication>
#include <QFile>
#include <cstdio>
#include "global.h"
#include "tcpmgr.h"
#include "filetcpmgr.h"
#include "callmgr.h"

// ================= 客户端日志系统（落盘 + 崩溃 dump） =================
#include <QMutex>
#include <QDateTime>
#include <QDir>
#include <QTextStream>

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")
#endif

QMutex g_log_mutex;
void llfcLogMessageHandler(QtMsgType type, const QMessageLogContext& ctx, const QString& msg)
{
    QMutexLocker locker(&g_log_mutex);
    QString level;
    switch (type) {
    case QtDebugMsg:    level = "DEBUG"; break;
    case QtInfoMsg:     level = "INFO";  break;
    case QtWarningMsg:  level = "WARN";  break;
    case QtCriticalMsg: level = "CRIT";  break;
    case QtFatalMsg:    level = "FATAL"; break;
    }
    QString time = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss.zzz");
    QString line = QString("[%1][%2] %3").arg(time).arg(level).arg(msg);

    // 落盘 logs/client.log（追加）
    QString logDir = QCoreApplication::applicationDirPath() + "/logs";
    QDir().mkpath(logDir);
    QFile f(logDir + "/client.log");
    if (f.open(QIODevice::Append | QIODevice::Text)) {
        QTextStream ts(&f);
        ts << line << "\n";
        f.close();
    }

    // 保留控制台/调试器输出：debug/info 走 stdout（黑），warn/critical/fatal 走 stderr（红）
    FILE* out = (type == QtDebugMsg || type == QtInfoMsg) ? stdout : stderr;
    fprintf(out, "%s\n", line.toUtf8().constData());
    fflush(out);
}

#ifdef _WIN32
LONG WINAPI llfcCrashHandler(EXCEPTION_POINTERS* ep)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    QString dumpDir = QCoreApplication::applicationDirPath() + "/crash";
    QDir().mkpath(dumpDir);
    char path[512];
    sprintf_s(path, sizeof(path), "%s/llfcchat_%04d%02d%02d_%02d%02d%02d.dmp",
              dumpDir.toLocal8Bit().constData(),
              st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    HANDLE hFile = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (hFile != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION mei;
        mei.ThreadId = GetCurrentThreadId();
        mei.ExceptionPointers = ep;
        mei.ClientPointers = FALSE;
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(),
                          hFile, MiniDumpNormal, &mei, NULL, NULL);
        CloseHandle(hFile);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif
int main(int argc, char *argv[])
{
    // 高 DPI 适配：按系统缩放比例自动缩放界面，避免换电脑/高分屏比例错乱
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
    QApplication a(argc, argv);

    qInstallMessageHandler(llfcLogMessageHandler);
#ifdef _WIN32
    SetUnhandledExceptionFilter(llfcCrashHandler);
#endif
    QFile qss(":/style/stylesheet.qss");

    if( qss.open(QFile::ReadOnly))
    {
        qDebug("open success");
        QString style = QLatin1String(qss.readAll());
        a.setStyleSheet(style);
        qss.close();
    }else{
         qDebug("Open failed");
     }


    // 获取当前应用程序的路径
    QString app_path = QCoreApplication::applicationDirPath();
    // 拼接文件名
    QString fileName = "config.ini";
    QString config_path = QDir::toNativeSeparators(app_path +
                             QDir::separator() + fileName);

    QSettings settings(config_path, QSettings::IniFormat);
    QString gate_host = settings.value("GateServer/host").toString();
    QString gate_port = settings.value("GateServer/port").toString();
    gate_url_prefix = "http://"+gate_host+":"+gate_port;

    //启动tcp线程
    TcpThread tcpthread;
    //启动资源网络线程
    FileTcpThread file_tcp_thread;
    // 提前创建通话管理器，保证未发起呼叫时也能收到来电
    CallMgr::GetInstance();
    MainWindow w;
    w.show();
    return a.exec();
}
