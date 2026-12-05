#-------------------------------------------------
#
# Project created by QtCreator 2024-02-27T14:01:20
#
#-------------------------------------------------

QT       += core gui network sql multimedia

greaterThan(QT_MAJOR_VERSION, 4): QT += widgets

TARGET = llfcchat
TEMPLATE = app
RC_ICONS = icon.ico
DESTDIR = ./bin

# 头文件搜索路径
INCLUDEPATH += core network login mainwindow chat bubbles contacts widgets call settings
# llfcrtc.dll 的纯 C ABI 头（rtcbridge.h），DLL 本身由 rtc/build_rtc.bat 产出
INCLUDEPATH += $$PWD/../rtc

DEFINES += QT_DEPRECATED_WARNINGS

CONFIG += c++11

SOURCES += \
    main.cpp \
    core/global.cpp \
    core/shortcutcfg.cpp \
    core/loginhistory.cpp \
    core/userdata.cpp \
    core/usermgr.cpp \
    network/tcpmgr.cpp \
    network/httpmgr.cpp \
    network/filetcpmgr.cpp \
    call/callmgr.cpp \
    call/calldialog.cpp \
    call/rtcengine.cpp \
    login/logindialog.cpp \
    login/registerdialog.cpp \
    login/resetdialog.cpp \
    login/loadingdlg.cpp \
    mainwindow/mainwindow.cpp \
    bubbles/BubbleFrame.cpp \
    bubbles/ChatItemBase.cpp \
    bubbles/TextBubble.cpp \
    bubbles/PictureBubble.cpp \
    bubbles/CallRecordCard.cpp \
    settings/SettingsDialog.cpp \
    settings/ShortcutKeyEdit.cpp \
    bubbles/MessageTextEdit.cpp \
    chat/chatdialog.cpp \
    chat/chatpage.cpp \
    chat/chatuserlist.cpp \
    chat/chatuserwid.cpp \
    chat/ChatView.cpp \
    contacts/contactuserlist.cpp \
    contacts/conuseritem.cpp \
    contacts/adduseritem.cpp \
    contacts/applyfriend.cpp \
    contacts/applyfrienditem.cpp \
    contacts/applyfriendlist.cpp \
    contacts/applyfriendpage.cpp \
    contacts/authenfriend.cpp \
    contacts/findfaildlg.cpp \
    contacts/findsuccessdlg.cpp \
    contacts/friendinfopage.cpp \
    contacts/friendlabel.cpp \
    contacts/grouptipitem.cpp \
    contacts/userinfopage.cpp \
    contacts/searchlist.cpp \
    widgets/clickedbtn.cpp \
    widgets/clickedlabel.cpp \
    widgets/clickedoncelabel.cpp \
    widgets/ClickableLabel.cpp \
    widgets/customizeedit.cpp \
    widgets/customizetextedit.cpp \
    widgets/imagecropperlabel.cpp \
    widgets/invaliditem.cpp \
    widgets/lineitem.cpp \
    widgets/listitembase.cpp \
    widgets/statelabel.cpp \
    widgets/statewidget.cpp \
    widgets/timerbtn.cpp

HEADERS += \
    core/global.h \
    core/shortcutcfg.h \
    core/loginhistory.h \
    core/singleton.h \
    core/userdata.h \
    core/usermgr.h \
    network/tcpmgr.h \
    network/httpmgr.h \
    network/filetcpmgr.h \
    call/callmgr.h \
    call/calldialog.h \
    call/irtcengine.h \
    call/rtcengine.h \
    ../rtc/rtcbridge.h \
    login/logindialog.h \
    login/registerdialog.h \
    login/resetdialog.h \
    login/loadingdlg.h \
    mainwindow/mainwindow.h \
    bubbles/BubbleFrame.h \
    bubbles/ChatItemBase.h \
    bubbles/TextBubble.h \
    bubbles/PictureBubble.h \
    bubbles/CallRecordCard.h \
    settings/SettingsDialog.h \
    settings/ShortcutKeyEdit.h \
    bubbles/MessageTextEdit.h \
    chat/chatdialog.h \
    chat/chatpage.h \
    chat/chatuserlist.h \
    chat/chatuserwid.h \
    chat/ChatView.h \
    contacts/contactuserlist.h \
    contacts/conuseritem.h \
    contacts/adduseritem.h \
    contacts/applyfriend.h \
    contacts/applyfrienditem.h \
    contacts/applyfriendlist.h \
    contacts/applyfriendpage.h \
    contacts/authenfriend.h \
    contacts/findfaildlg.h \
    contacts/findsuccessdlg.h \
    contacts/friendinfopage.h \
    contacts/friendlabel.h \
    contacts/grouptipitem.h \
    contacts/userinfopage.h \
    contacts/searchlist.h \
    widgets/clickedbtn.h \
    widgets/clickedlabel.h \
    widgets/clickedoncelabel.h \
    widgets/ClickableLabel.h \
    widgets/customizeedit.h \
    widgets/customizetextedit.h \
    widgets/imagecropperlabel.h \
    widgets/imagecropperdialog.h \
    widgets/invaliditem.h \
    widgets/lineitem.h \
    widgets/listitembase.h \
    widgets/statelabel.h \
    widgets/statewidget.h \
    widgets/timerbtn.h

FORMS += \
    login/logindialog.ui \
    login/registerdialog.ui \
    login/resetdialog.ui \
    login/loadingdlg.ui \
    mainwindow/mainwindow.ui \
    chat/chatdialog.ui \
    chat/chatpage.ui \
    chat/chatuserwid.ui \
    contacts/adduseritem.ui \
    contacts/applyfriend.ui \
    contacts/applyfrienditem.ui \
    contacts/applyfriendpage.ui \
    contacts/authenfriend.ui \
    contacts/conuseritem.ui \
    contacts/findfaildlg.ui \
    contacts/findsuccessdlg.ui \
    contacts/friendinfopage.ui \
    contacts/friendlabel.ui \
    contacts/grouptipitem.ui \
    contacts/userinfopage.ui \
    widgets/lineitem.ui

# Default rules for deployment.
qnx: target.path = /tmp/$${TARGET}/bin
else: unix:!android: target.path = /opt/$${TARGET}/bin
!isEmpty(target.path): INSTALLS += target

RESOURCES += \
    rc.qrc

CONFIG(debug, debug|release) {
    message("debug mode")
    TargetConfig = $${PWD}/config.ini
    TargetConfig = $$replace(TargetConfig, /, \\)
    OutputDir =  $${OUT_PWD}/$${DESTDIR}
    OutputDir = $$replace(OutputDir, /, \\)
    QMAKE_POST_LINK += copy /Y \"$$TargetConfig\" \"$$OutputDir\" &
    StaticDir = $${PWD}/static
    StaticDir = $$replace(StaticDir, /, \\)
    QMAKE_POST_LINK += xcopy /Y /E /I \"$$StaticDir\" \"$$OutputDir\\static\\\"
}else{
    message("release mode")
    TargetConfig = $${PWD}/config.ini
    TargetConfig = $$replace(TargetConfig, /, \\)
    OutputDir =  $${OUT_PWD}/$${DESTDIR}
    OutputDir = $$replace(OutputDir, /, \\)
    QMAKE_POST_LINK += copy /Y \"$$TargetConfig\" \"$$OutputDir\" &
    StaticDir = $${PWD}/static
    StaticDir = $$replace(StaticDir, /, \\)
    QMAKE_POST_LINK += xcopy /Y /E /I \"$$StaticDir\" \"$$OutputDir\\static\\\" &
    # 生成后事件：先用 windeployqt 部署 Qt 运行库，再复制到 NSIS 打包目录
    Windeploy = $$[QT_INSTALL_BINS]/windeployqt.exe
    Windeploy = $$replace(Windeploy, /, \\)
    PackageDir = $${PWD}/../../NSIS_SetupSkin/FilesToInstall
    PackageDir = $$replace(PackageDir, /, \\)
    QMAKE_POST_LINK += \"$$Windeploy\" --release --no-translations --no-compiler-runtime \"$$OutputDir\\llfcchat.exe\" &
    QMAKE_POST_LINK += xcopy /Y /E /I \"$$OutputDir\\*\" \"$$PackageDir\\\" &
    QMAKE_POST_LINK += del /Q \"$$PackageDir\\*.ilk\" \"$$PackageDir\\*.pdb\" &
    QMAKE_POST_LINK += if exist \"$$PackageDir\\logs\" rmdir /S /Q \"$$PackageDir\\logs\" &
    QMAKE_POST_LINK += if exist \"$$PackageDir\\crash\" rmdir /S /Q \"$$PackageDir\\crash\"
}

win32-msvc*:QMAKE_CXXFLAGS += /wd"4819" /utf-8

# 媒体库（P1）：llfcrtc.dll 拷到 exe 同目录；不存在时跳过，通话自动降级为无媒体
RtcDllPath = $${PWD}/../rtc/out/llfcrtc.dll
RtcDllPath = $$replace(RtcDllPath, /, \\)
QMAKE_POST_LINK += & if exist \"$$RtcDllPath\" copy /Y \"$$RtcDllPath\" \"$$OutputDir\"

