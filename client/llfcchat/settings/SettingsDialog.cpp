#include "SettingsDialog.h"

#include "ShortcutKeyEdit.h"

#include <QCheckBox>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QListWidget>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSpinBox>
#include <QToolTip>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QUrl>
#include <QVBoxLayout>

#include "global.h"
#include "usermgr.h"

namespace {

const char* kQss = R"(
QDialog { background: #FFFFFF; }
QListWidget#settingsNav {
    background: #F5F6F7; border: none; outline: none; padding: 10px 8px;
}
QListWidget#settingsNav::item {
    height: 40px; border-radius: 4px; color: #1A1B1C; font-size: 13px;
    padding-left: 14px;
}
QListWidget#settingsNav::item:hover { background: #E8E9EA; }
QListWidget#settingsNav::item:selected { background: #07C160; color: #FFFFFF; }
QListWidget#settingsNav::item:selected:hover { background: #07C160; }
QLabel#sectionTitle { color: #8A8A8A; font-size: 12px; }
QLabel#rowTitle { color: #1A1B1C; font-size: 13px; }
QLabel#rowSub { color: #9A9A9A; font-size: 11px; }
QLabel#accountName { color: #1A1B1C; font-size: 15px; font-weight: bold; }
QLabel#aboutName { color: #1A1B1C; font-size: 17px; font-weight: bold; }
QPushButton#pillBtn {
    background: #F2F3F5; border: none; border-radius: 4px;
    padding: 6px 14px; color: #1A1B1C; font-size: 12px;
}
QPushButton#pillBtn:hover { background: #E6E8EA; }
QCheckBox { spacing: 0px; }
QCheckBox::indicator {
    width: 34px; height: 20px; border-radius: 10px; background: #D8D8D8;
}
QCheckBox::indicator:checked { background: #07C160; }
QSpinBox {
    border: 1px solid #E5E5E5; border-radius: 4px; padding: 3px 6px;
    color: #1A1B1C; background: #FFFFFF; font-size: 12px;
}
)";

QLabel* SectionTitle(const QString& text, QWidget* parent)
{
    QLabel* lb = new QLabel(text, parent);
    lb->setObjectName("sectionTitle");
    return lb;
}

QFrame* HLine(QWidget* parent)
{
    QFrame* f = new QFrame(parent);
    f->setFixedHeight(1);
    f->setStyleSheet(QStringLiteral("background:#EFEFEF;border:none;"));
    return f;
}

QPushButton* PillButton(const QString& text, QWidget* parent)
{
    QPushButton* btn = new QPushButton(text, parent);
    btn->setObjectName("pillBtn");
    btn->setCursor(Qt::PointingHandCursor);
    return btn;
}

QCheckBox* Switch(bool checked, QWidget* parent)
{
    QCheckBox* cb = new QCheckBox(parent);
    cb->setChecked(checked);
    cb->setCursor(Qt::PointingHandCursor);
    cb->setFixedWidth(36);
    return cb;
}

QWidget* Row(const QString& title, const QString& sub, QWidget* right, QWidget* parent)
{
    QWidget* row = new QWidget(parent);
    QHBoxLayout* h = new QHBoxLayout(row);
    h->setContentsMargins(0, 11, 0, 11);
    h->setSpacing(12);

    QVBoxLayout* v = new QVBoxLayout();
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(2);

    QLabel* t = new QLabel(title, row);
    t->setObjectName("rowTitle");
    v->addWidget(t);

    if (!sub.isEmpty()) {
        QLabel* s = new QLabel(sub, row);
        s->setObjectName("rowSub");
        s->setWordWrap(true);
        v->addWidget(s);
    }

    h->addLayout(v, 1);
    if (right != nullptr) {
        h->addWidget(right, 0, Qt::AlignVCenter);
    }
    return row;
}

QPixmap RoundedAvatar(const QString& icon, int size)
{
    QPixmap src(icon);
    if (src.isNull()) {
        src.load(QStringLiteral(":/res/head_1.jpg"));
    }
    src = src.scaled(size, size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    QPixmap out(size, size);
    out.fill(Qt::transparent);
    QPainter p(&out);
    p.setRenderHint(QPainter::Antialiasing);
    QPainterPath path;
    path.addRoundedRect(0, 0, size, size, 8, 8);
    p.setClipPath(path);
    p.drawPixmap(0, 0, src);
    return out;
}

qint64 DirSize(const QString& path)
{
    qint64 total = 0;
    QDirIterator it(path, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        total += it.fileInfo().size();
    }
    return total;
}

QString HumanSize(qint64 bytes)
{
    if (bytes < 1024) {
        return QStringLiteral("%1 B").arg(bytes);
    }
    if (bytes < 1024 * 1024) {
        return QStringLiteral("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
    }
    if (bytes < 1024LL * 1024 * 1024) {
        return QStringLiteral("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
    }
    return QStringLiteral("%1 GB").arg(bytes / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

QString DataRoot()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
}

}

SettingsDialog::SettingsDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("设置"));
    setWindowIcon(QIcon(QStringLiteral(":/res/chat_icon.png")));
    setMinimumSize(660, 460);
    resize(720, 520);
    setStyleSheet(QString::fromUtf8(kQss));

    QHBoxLayout* root = new QHBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    _nav = new QListWidget(this);
    _nav->setObjectName(QStringLiteral("settingsNav"));
    _nav->setFixedWidth(170);
    _nav->setFrameShape(QFrame::NoFrame);
    _nav->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _nav->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    const QStringList titles = {
        QStringLiteral("账号与存储"),
        QStringLiteral("快捷键"),
        QStringLiteral("关于 llfcchat")
    };
    for (int i = 0; i < titles.size(); ++i) {
        QListWidgetItem* item = new QListWidgetItem(titles.at(i), _nav);
        item->setSizeHint(QSize(0, 40));
        item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        Q_UNUSED(i)
    }
    _nav->setCurrentRow(0);

    _stack = new QStackedWidget(this);
    _stack->addWidget(WrapPage(BuildAccountPage()));
    _stack->addWidget(WrapPage(BuildShortcutPage()));
    _stack->addWidget(WrapPage(BuildAboutPage()));

    root->addWidget(_nav);
    root->addWidget(_stack, 1);

    connect(_nav, &QListWidget::currentRowChanged, _stack, &QStackedWidget::setCurrentIndex);
}

QWidget* SettingsDialog::WrapPage(QWidget* content)
{
    QScrollArea* sa = new QScrollArea();
    sa->setWidgetResizable(true);
    sa->setFrameShape(QFrame::NoFrame);
    sa->setStyleSheet(QStringLiteral("QScrollArea{background:#FFFFFF;}"));
    sa->setWidget(content);
    return sa;
}

QWidget* SettingsDialog::BuildAccountPage()
{
    QWidget* page = new QWidget();
    QVBoxLayout* v = new QVBoxLayout(page);
    v->setContentsMargins(28, 20, 28, 20);
    v->setSpacing(0);

    auto info = UserMgr::GetInstance()->GetUserInfo();
    const QString name = info ? info->_name : QStringLiteral("未登录");
    const int uid = info ? info->_uid : 0;
    const QString icon = info ? info->_icon : QString();

    // 账号信息
    QWidget* accountRow = new QWidget(page);
    QHBoxLayout* ah = new QHBoxLayout(accountRow);
    ah->setContentsMargins(0, 4, 0, 14);
    ah->setSpacing(12);

    QLabel* avatar = new QLabel(accountRow);
    avatar->setFixedSize(48, 48);
    avatar->setPixmap(RoundedAvatar(icon, 48));
    ah->addWidget(avatar, 0, Qt::AlignTop);

    QVBoxLayout* av = new QVBoxLayout();
    av->setContentsMargins(0, 3, 0, 0);
    av->setSpacing(4);
    QLabel* nameLb = new QLabel(name, accountRow);
    nameLb->setObjectName("accountName");
    QLabel* idLb = new QLabel(QStringLiteral("@%1").arg(uid), accountRow);
    idLb->setObjectName("rowSub");
    av->addWidget(nameLb);
    av->addWidget(idLb);
    ah->addLayout(av, 1);

    v->addWidget(accountRow);

    v->addWidget(SectionTitle(QStringLiteral("账号"), page));
    v->addSpacing(2);

    QLabel* autoLb = new QLabel(QStringLiteral("自动"), page);
    autoLb->setObjectName("rowTitle");
    autoLb->setStyleSheet(QStringLiteral("background:#F2F3F5;border-radius:4px;padding:5px 12px;"));
    v->addWidget(Row(QStringLiteral("登录方式"),
                     QStringLiteral("在本机登录无需手机确认"),
                     autoLb, page));

    v->addWidget(HLine(page));

    QSettings st(QStringLiteral("llfcchat"), QStringLiteral("llfcchat"));
    QCheckBox* keepHistory = Switch(st.value(QStringLiteral("setting/keep_history"), true).toBool(), page);
    connect(keepHistory, &QCheckBox::toggled, this, [](bool on) {
        QSettings s(QStringLiteral("llfcchat"), QStringLiteral("llfcchat"));
        s.setValue(QStringLiteral("setting/keep_history"), on);
    });
    v->addWidget(Row(QStringLiteral("保留聊天记录"), QString(), keepHistory, page));

    v->addSpacing(18);
    v->addWidget(SectionTitle(QStringLiteral("存储"), page));
    v->addSpacing(2);

    const QString root_path = DataRoot();
    QPushButton* manageBtn = PillButton(QStringLiteral("管理"), page);
    connect(manageBtn, &QPushButton::clicked, this, [root_path]() {
        if (!root_path.isEmpty()) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(root_path));
        }
    });
    const QString sizeText = HumanSize(DirSize(root_path));
    v->addWidget(Row(QStringLiteral("存储空间"), sizeText, manageBtn, page));

    v->addWidget(HLine(page));

    QPushButton* openBtn = PillButton(QStringLiteral("打开目录"), page);
    connect(openBtn, &QPushButton::clicked, this, [root_path]() {
        if (!root_path.isEmpty()) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(root_path));
        }
    });
    v->addWidget(Row(QStringLiteral("存储位置"), root_path, openBtn, page));

    v->addWidget(HLine(page));

    QSpinBox* mbBox = new QSpinBox(page);
    mbBox->setRange(1, 1024);
    mbBox->setFixedWidth(86);
    mbBox->setSuffix(QStringLiteral(" MB"));
    mbBox->setValue(st.value(QStringLiteral("setting/auto_download_mb"), 20).toInt());
    connect(mbBox, static_cast<void(QSpinBox::*)(int)>(&QSpinBox::valueChanged), this, [](int v) {
        QSettings s(QStringLiteral("llfcchat"), QStringLiteral("llfcchat"));
        s.setValue(QStringLiteral("setting/auto_download_mb"), v);
    });

    QWidget* autoBox = new QWidget(page);
    QHBoxLayout* autoLay = new QHBoxLayout(autoBox);
    autoLay->setContentsMargins(0, 0, 0, 0);
    autoLay->setSpacing(8);
    autoLay->addWidget(new QLabel(QStringLiteral("小于"), autoBox));
    autoLay->addWidget(mbBox);
    autoLay->addWidget(new QLabel(QStringLiteral("的文件"), autoBox));
    autoLay->addWidget(Switch(st.value(QStringLiteral("setting/auto_download"), true).toBool(), autoBox));
    v->addWidget(Row(QStringLiteral("自动下载"),
                     QStringLiteral("接收到文件时自动开始下载"),
                     autoBox, page));

    v->addStretch();
    return page;
}

QWidget* SettingsDialog::BuildShortcutPage()
{
    QWidget* page = new QWidget();
    QVBoxLayout* v = new QVBoxLayout(page);
    v->setContentsMargins(28, 20, 28, 20);
    v->setSpacing(0);

    v->addWidget(SectionTitle(QStringLiteral("聊天"), page));
    v->addSpacing(2);

    // 发送消息：可配置键位 + 启用标记
    QWidget* sendBox = new QWidget(page);
    QHBoxLayout* sh = new QHBoxLayout(sendBox);
    sh->setContentsMargins(0, 0, 0, 0);
    sh->setSpacing(6);

    ShortcutKeyEdit* keyEdit = new ShortcutKeyEdit(sendBox);
    sh->addWidget(keyEdit, 0, Qt::AlignVCenter);

    QPushButton* okBtn = new QPushButton(QString::fromUtf8("\xE2\x9C\x93"), sendBox);
    okBtn->setFixedSize(20, 20);
    okBtn->setCursor(Qt::PointingHandCursor);
    okBtn->setToolTip(QStringLiteral("已启用"));
    okBtn->setStyleSheet(QStringLiteral(
        "QPushButton{background:#07C160;border:none;border-radius:10px;color:#FFFFFF;font-size:12px;}"
        "QPushButton:pressed{background:#06AD56;}"));
    connect(okBtn, &QPushButton::clicked, this, [okBtn, keyEdit]() {
        QToolTip::showText(okBtn->mapToGlobal(QPoint(-12, -32)),
                           QStringLiteral("发送快捷键：%1").arg(keyEdit->KeyText()), okBtn);
    });
    sh->addWidget(okBtn, 0, Qt::AlignVCenter);

    v->addWidget(Row(QStringLiteral("发送消息"), QString(), sendBox, page));
    v->addWidget(HLine(page));

    // 换行提示跟随发送键变化
    QLabel* wrapKey = new QLabel(page);
    wrapKey->setStyleSheet(QStringLiteral(
        "color:#5A5A5A;background:#F2F3F5;border-radius:4px;padding:4px 10px;font-size:12px;"));

    auto refreshWrap = [wrapKey, keyEdit]() {
        const bool ctrl_mode = keyEdit->KeyText() == QStringLiteral("Ctrl+Enter");
        wrapKey->setText(ctrl_mode ? QStringLiteral("Enter") : QStringLiteral("Shift + Enter"));
    };
    refreshWrap();
    connect(keyEdit, &ShortcutKeyEdit::sig_key_changed, this, [refreshWrap](const QString&) {
        refreshWrap();
    });

    v->addWidget(Row(QStringLiteral("换行"), QString(), wrapKey, page));
    v->addWidget(HLine(page));

    const QList<QPair<QString, QString>> items = {
        {QStringLiteral("打开设置"), QStringLiteral("Ctrl + ,")},
        {QStringLiteral("发起通话"), QStringLiteral("Ctrl + Shift + C")}
    };

    for (int i = 0; i < items.size(); ++i) {
        QLabel* key = new QLabel(items.at(i).second, page);
        key->setStyleSheet(QStringLiteral(
            "color:#5A5A5A;background:#F2F3F5;border-radius:4px;padding:4px 10px;font-size:12px;"));
        v->addWidget(Row(items.at(i).first, QString(), key, page));
        if (i + 1 < items.size()) {
            v->addWidget(HLine(page));
        }
    }

    v->addSpacing(16);
    QLabel* tip = new QLabel(
        QStringLiteral("发送键即时生效，保存在本机，重启后仍然有效。选中 Ctrl + Enter 后，单独按 Enter 即为换行。"),
        page);
    tip->setObjectName("rowSub");
    tip->setWordWrap(true);
    v->addWidget(tip);

    v->addStretch();
    return page;
}

QWidget* SettingsDialog::BuildAboutPage()
{
    QWidget* page = new QWidget();
    QVBoxLayout* v = new QVBoxLayout(page);
    v->setContentsMargins(28, 20, 28, 20);
    v->setSpacing(0);

    v->addStretch();

    QLabel* logo = new QLabel(page);
    logo->setFixedSize(72, 72);
    logo->setPixmap(RoundedAvatar(QStringLiteral(":/res/chat_icon.png"), 72));
    logo->setAlignment(Qt::AlignCenter);
    v->addWidget(logo, 0, Qt::AlignHCenter);

    v->addSpacing(12);

    QLabel* appName = new QLabel(QStringLiteral("llfcchat"), page);
    appName->setObjectName("aboutName");
    appName->setAlignment(Qt::AlignCenter);
    v->addWidget(appName);

    v->addSpacing(6);

    QLabel* version = new QLabel(
        QStringLiteral("版本 1.0.0 · 构建 %1").arg(QString::fromLatin1(__DATE__)), page);
    version->setObjectName("rowSub");
    version->setAlignment(Qt::AlignCenter);
    v->addWidget(version);

    v->addSpacing(18);

    QLabel* desc = new QLabel(
        QStringLiteral("局域网即时通讯客户端，支持私聊、文件传输与点对点音视频通话。"),
        page);
    desc->setObjectName("rowTitle");
    desc->setAlignment(Qt::AlignCenter);
    desc->setWordWrap(true);
    v->addWidget(desc);

    v->addSpacing(10);

    QLabel* tech = new QLabel(
        QStringLiteral("Qt 5.15.2 · Boost.Asio · gRPC · MySQL · Redis · WebRTC"),
        page);
    tech->setObjectName("rowSub");
    tech->setAlignment(Qt::AlignCenter);
    v->addWidget(tech);

    v->addStretch();
    return page;
}