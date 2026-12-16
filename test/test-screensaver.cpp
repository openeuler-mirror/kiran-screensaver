/**
 * Copyright (c) 2020 ~ 2026 KylinSec Co., Ltd.
 * kiran-screensaver is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *          http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 *
 * Author:     liuxinhao <liuxinhao@kylinsec.com.cn>
 */
#include "test-screensaver.h"
#include <qt5-log-i.h>
#include <signal.h>
#include <QApplication>
#include <QDBusInterface>
#include <QDebug>
#include <QGraphicsEffect>
#include <QLoggingCategory>
#include <QProcess>
#include <QSignalSpy>
#include <QX11Info>
#include "common/dbus-session.h"
#include "common/test-utils.h"
#include "common/xephyr-process.h"
#include "grab.h"
#include "kiran_screensaver_proxy.h"
#include "manager.h"
#include "screensaver/screensaver-base.h"
#include "view/window.h"

#include <QElapsedTimer>

#include <xcb/xcb.h>
#include <xcb/xproto.h>

#define DEFAULT_TIMEOUT 2000
#define WAIT_UI_SHOW() QTest::qWait(5000)

namespace Kiran
{
namespace ScreenSaver
{
namespace
{
// 锁屏窗口由 ScreenManager 以无父对象方式创建，只能从顶层窗口查找
Window* findBackgroundWindow()
{
    for (QWidget* widget : QApplication::topLevelWidgets())
    {
        auto window = qobject_cast<Window*>(widget);
        if (window != nullptr && window->isVisible())
        {
            return window;
        }
    }
    return nullptr;
}

// 认证框由解锁框插件创建，是背景窗口下除屏保外的唯一 QWidget 子对象
QWidget* findLockerWidget()
{
    Window* window = findBackgroundWindow();
    if (window == nullptr)
    {
        return nullptr;
    }

    for (QObject* child : window->children())
    {
        auto widget = qobject_cast<QWidget*>(child);
        if (widget != nullptr && qobject_cast<ScreensaverBase*>(widget) == nullptr)
        {
            return widget;
        }
    }
    return nullptr;
}

// 认证框显示/隐藏由插件通过透明度动画完成，控件本身始终保持 visible
qreal lockerOpacity(QWidget* locker)
{
    auto effect = qobject_cast<QGraphicsOpacityEffect*>(locker->graphicsEffect());
    return effect != nullptr ? effect->opacity() : -1.0;
}

bool waitForLockerShown(bool shown, int timeoutMs = 3000)
{
    QElapsedTimer timer;
    timer.start();

    while (timer.elapsed() < timeoutMs)
    {
        QWidget* locker = findLockerWidget();
        if (locker != nullptr && (lockerOpacity(locker) > 0.5) == shown)
        {
            return true;
        }
        QTest::qWait(50);
    }
    return false;
}

// Lock 等代理方法为异步调用，服务端按同一总线连接的消息顺序处理。
// 阻塞等待一个带返回值的调用，可确保此前发出的请求已被处理，
// 避免在请求尚未到达时做出负向断言。
bool waitForDbusProcessed(KiranScreenSaverProxy* proxy)
{
    auto reply = proxy->GetActive();
    reply.waitForFinished();
    if (reply.isError())
    {
        qWarning() << "waitForDbusProcessed failed:" << reply.error().message();
        return false;
    }
    return true;
}

// 独立 xcb 连接尝试抓取键盘，验证输入确实被锁屏进程独占
int queryKeyboardGrabStatus()
{
    xcb_connection_t* connection = xcb_connect(nullptr, nullptr);
    if (connection == nullptr || xcb_connection_has_error(connection))
    {
        if (connection != nullptr)
        {
            xcb_disconnect(connection);
        }
        return -1;
    }

    xcb_screen_iterator_t screenIter = xcb_setup_roots_iterator(xcb_get_setup(connection));
    auto cookie = xcb_grab_keyboard(connection,
                                    true,
                                    screenIter.data->root,
                                    XCB_CURRENT_TIME,
                                    XCB_GRAB_MODE_ASYNC,
                                    XCB_GRAB_MODE_ASYNC);
    xcb_grab_keyboard_reply_t* reply = xcb_grab_keyboard_reply(connection, cookie, nullptr);

    int status = reply != nullptr ? reply->status : -1;
    if (reply != nullptr)
    {
        free(reply);
        if (status == XCB_GRAB_STATUS_SUCCESS)
        {
            xcb_ungrab_keyboard(connection, XCB_CURRENT_TIME);
        }
    }

    xcb_flush(connection);
    xcb_disconnect(connection);
    return status;
}

void ensureDeactivated(KiranScreenSaverProxy* proxy)
{
    if (!proxy->GetActive().value())
    {
        return;
    }

    QSignalSpy spy(proxy, &KiranScreenSaverProxy::ActiveChanged);
    proxy->SetActive(false);
    if (spy.count() == 0)
    {
        spy.wait(DEFAULT_TIMEOUT);
    }
    // 等待窗口销毁和输入抓取释放
    QTest::qWait(500);
}

bool invokeIdleNotice(Manager* manager, bool effect)
{
    bool handled = false;
    const bool invoked = QMetaObject::invokeMethod(
        manager, "onWatcherIdleNoticeChanged", Qt::DirectConnection,
        Q_ARG(bool, effect), Q_ARG(bool&, handled));
    return invoked && handled;
}
}  // namespace

void TestScreenSaver::initTestCase()
{
    manager = new Manager();
    QVERIFY2(manager->init(), "Failed to init manager");

    kiranScreenSaverProxy = new KiranScreenSaverProxy("com.kylinsec.Kiran.ScreenSaver",
                                                      "/com/kylinsec/Kiran/ScreenSaver",
                                                      QDBusConnection::sessionBus(),
                                                      this);
    QVERIFY2(kiranScreenSaverProxy->isValid(),
             "Failed to create kiran screen saver proxy");
}

void TestScreenSaver::cleanupTestCase()
{
    if (manager == nullptr && kiranScreenSaverProxy == nullptr)
        return;

    if (kiranScreenSaverProxy != nullptr)
        ensureDeactivated(kiranScreenSaverProxy);

    delete manager;
    manager = nullptr;
    delete kiranScreenSaverProxy;
    kiranScreenSaverProxy = nullptr;
}

void TestScreenSaver::testInhibit()
{
    inhibitorCookie = kiranScreenSaverProxy->Inhibit("test", "test");
    QVERIFY2(inhibitorCookie != 0, "Foreign cookie is 0");
}

void TestScreenSaver::testGetInhibitors()
{
    // Application="test"; Since="2026-01-09T11:17:24"; Reason="test"
    const QStringList inhibitors = kiranScreenSaverProxy->GetInhibitors();

    QString inhibitorsString = inhibitors.join('\n');
    QVERIFY2(inhibitors.size() == 1, QString("Inhibitors size is not 1: %1").arg(inhibitorsString).toStdString().c_str());

    QString inhibitor = inhibitors.first();

    QString application = inhibitor.split(';').first().split('=').last();
    application = application.remove('\"');
    QVERIFY2(application == "test", QString("Application is not test: %1").arg(application).toStdString().c_str());

    QString reason = inhibitor.split(';').at(2).split('=').last();
    reason = reason.remove('\"');
    QVERIFY2(reason == "test", QString("Reason is not test: %1").arg(reason).toStdString().c_str());
}

void TestScreenSaver::testUninhibit()
{
    auto reply = kiranScreenSaverProxy->UnInhibit(inhibitorCookie);
    QVERIFY2(!reply.isError(), QString("UnInhibit has error: %1").arg(reply.error().message()).toStdString().c_str());

    const QStringList inhibitors = kiranScreenSaverProxy->GetInhibitors();
    QVERIFY2(inhibitors.isEmpty(), QString("Inhibitors is not empty: %1").arg(inhibitors.join('\n')).toStdString().c_str());
}

void TestScreenSaver::testLock()
{
    QSignalSpy spy(kiranScreenSaverProxy, &KiranScreenSaverProxy::ActiveChanged);
    kiranScreenSaverProxy->Lock();

    QVERIFY2(spy.wait(DEFAULT_TIMEOUT), "Failed to wait for ActiveChanged signal");
    QVERIFY2(spy.count() == 1, "ActiveChanged signal count is not 1");
    QVERIFY2(spy.takeFirst().at(0).toBool() == true, "ActiveChanged signal is not true");
    QVERIFY2(kiranScreenSaverProxy->GetActiveTime() != 0, "ActiveTime is 0");

    WAIT_UI_SHOW();
}

void TestScreenSaver::testUnlock()
{
    QSignalSpy spy(kiranScreenSaverProxy, &KiranScreenSaverProxy::ActiveChanged);
    kiranScreenSaverProxy->Unlock();

    QVERIFY2(spy.wait(DEFAULT_TIMEOUT), "Failed to wait for ActiveChanged signal");
    QVERIFY2(spy.count() == 1, "ActiveChanged signal count is not 1");
    QVERIFY2(spy.takeFirst().at(0).toBool() == false, "ActiveChanged signal is not false");

    WAIT_UI_SHOW();
}

void TestScreenSaver::testActivate()
{
    QSignalSpy spy(kiranScreenSaverProxy, &KiranScreenSaverProxy::ActiveChanged);
    kiranScreenSaverProxy->SetActive(true);

    QVERIFY2(spy.wait(DEFAULT_TIMEOUT), "Failed to wait for ActiveChanged signal");
    QVERIFY2(spy.count() == 1, "ActiveChanged signal count is not 1");
    QVERIFY2(spy.takeFirst().at(0).toBool() == true, "ActiveChanged signal is not true");

    WAIT_UI_SHOW();
}

void TestScreenSaver::testDeactivate()
{
    QSignalSpy spy(kiranScreenSaverProxy, &KiranScreenSaverProxy::ActiveChanged);
    kiranScreenSaverProxy->SetActive(false);

    QVERIFY2(spy.wait(DEFAULT_TIMEOUT), "Failed to wait for ActiveChanged signal");
    QVERIFY2(spy.count() == 1, "ActiveChanged signal count is not 1");
    QVERIFY2(spy.takeFirst().at(0).toBool() == false, "ActiveChanged signal is not false");
}

// 路径 1：桌面状态下 Lock，认证框应显示并真正锁定
void TestScreenSaver::testLockFromDesktop()
{
    ensureDeactivated(kiranScreenSaverProxy);
    QVERIFY2(findBackgroundWindow() == nullptr, "screensaver window exists when inactive");

    QSignalSpy activeSpy(kiranScreenSaverProxy, &KiranScreenSaverProxy::ActiveChanged);
    kiranScreenSaverProxy->Lock();

    QVERIFY2(activeSpy.wait(DEFAULT_TIMEOUT), "Failed to wait for ActiveChanged signal");
    QVERIFY2(waitForDbusProcessed(kiranScreenSaverProxy), "Lock request was not processed by the daemon");
    QVERIFY2(kiranScreenSaverProxy->GetActive().value(), "desktop Lock did not activate screensaver");
    QVERIFY2(kiranScreenSaverProxy->GetActiveTime() != 0, "ActiveTime is 0");

    QWidget* locker = findLockerWidget();
    QVERIFY2(locker != nullptr, "locker widget was not created after desktop Lock");
    QVERIFY2(waitForLockerShown(true), "locker widget was not shown after desktop Lock");
    QVERIFY2(queryKeyboardGrabStatus() == XCB_GRAB_STATUS_ALREADY_GRABBED,
             "keyboard was not grabbed after desktop Lock");

    // 已锁定时按键不能取消屏保
    Window* window = findBackgroundWindow();
    QVERIFY2(window != nullptr, "screensaver window disappeared");
    QTest::keyClick(window, Qt::Key_A);
    QTest::qWait(300);
    QVERIFY2(kiranScreenSaverProxy->GetActive().value(),
             "key press dismissed the locked screen");

    ensureDeactivated(kiranScreenSaverProxy);
}

// 路径 2：仅屏保已激活（非空闲触发与空闲仅屏保在 ScreenManager 中状态一致）后 Lock
void TestScreenSaver::testLockAfterScreensaverActive()
{
    ensureDeactivated(kiranScreenSaverProxy);

    QSignalSpy activeSpy(kiranScreenSaverProxy, &KiranScreenSaverProxy::ActiveChanged);
    kiranScreenSaverProxy->SetActive(true);

    QVERIFY2(activeSpy.wait(DEFAULT_TIMEOUT), "Failed to wait for ActiveChanged signal");
    QVERIFY2(kiranScreenSaverProxy->GetActive().value(), "screensaver did not activate");
    Window* window = findBackgroundWindow();
    QVERIFY2(window != nullptr, "screensaver window was not created");
    QVERIFY2(findLockerWidget() == nullptr, "locker must not be created before Lock");

    kiranScreenSaverProxy->Lock();
    QVERIFY2(waitForDbusProcessed(kiranScreenSaverProxy), "Lock request was not processed by the daemon");

    // 认证框由插件在 Lock 处理中创建，插件初始化/淡入可能较慢，轮询等待而非一次性快照
    QTRY_VERIFY2_WITH_TIMEOUT(findLockerWidget() != nullptr,
                              "locker widget was not created after Lock during active screensaver",
                              3000);

    QWidget* locker = findLockerWidget();
    bool lockerShown = waitForLockerShown(true);
    bool grabHeld = queryKeyboardGrabStatus() == XCB_GRAB_STATUS_ALREADY_GRABBED;

    // 锁定后按键不能取消屏保（修复前该按键会直接退出屏保，等同于未锁定）
    QTest::keyClick(window, Qt::Key_A);
    QTest::qWait(500);
    bool stillActive = kiranScreenSaverProxy->GetActive().value();

    QStringList problems;
    if (locker == nullptr)
    {
        problems << "no locker widget created";
    }
    else if (!lockerShown)
    {
        problems << QString("locker not shown (opacity=%1)").arg(lockerOpacity(locker));
    }
    if (!stillActive)
    {
        problems << "screen was dismissed by key press";
    }
    if (!grabHeld)
    {
        problems << "keyboard grab not held";
    }

    QVERIFY2(problems.isEmpty(),
             qPrintable("Lock during active screensaver was ineffective: " + problems.join("; ")));

    ensureDeactivated(kiranScreenSaverProxy);
}

// 路径 3：已锁定但认证框隐藏时重复 Lock
// 认证框隐藏状态由真实按键 Escape 触发，与"空闲时屏保+锁屏"配置下
// setLockVisible(false) 得到的 ScreenManager 状态一致。
void TestScreenSaver::testRepeatedLockWhenLockerHidden()
{
    ensureDeactivated(kiranScreenSaverProxy);

    QSignalSpy activeSpy(kiranScreenSaverProxy, &KiranScreenSaverProxy::ActiveChanged);
    kiranScreenSaverProxy->Lock();
    QVERIFY2(activeSpy.wait(DEFAULT_TIMEOUT), "Failed to wait for ActiveChanged signal");
    QVERIFY2(waitForDbusProcessed(kiranScreenSaverProxy), "Lock request was not processed by the daemon");
    QVERIFY2(waitForLockerShown(true), "locker was not shown before hiding");

    Window* window = findBackgroundWindow();
    QVERIFY2(window != nullptr, "screensaver window disappeared");
    QTest::keyClick(window, Qt::Key_Escape);
    QVERIFY2(waitForLockerShown(false), "Escape did not hide locker");

    QSignalSpy repeatSpy(kiranScreenSaverProxy, &KiranScreenSaverProxy::ActiveChanged);
    kiranScreenSaverProxy->Lock();
    QVERIFY2(waitForDbusProcessed(kiranScreenSaverProxy), "repeated Lock request was not processed by the daemon");

    // 重复 Lock 后锁屏必须保持激活且输入抓取不被释放。
    QWidget* locker = findLockerWidget();
    const qreal opacity = locker != nullptr ? lockerOpacity(locker) : -1.0;
    const bool active = kiranScreenSaverProxy->GetActive().value();
    const int grabStatus = queryKeyboardGrabStatus();
    qInfo() << "[path3] repeated Lock: locker" << (locker != nullptr ? "present" : "absent")
            << "opacity" << opacity << "active" << active << "grabStatus" << grabStatus;

    QVERIFY2(repeatSpy.count() == 0, "repeated Lock emitted unexpected ActiveChanged");
    QVERIFY2(active, "repeated Lock left screen unlocked");
    QVERIFY2(grabStatus == XCB_GRAB_STATUS_ALREADY_GRABBED,
             "keyboard grab was released by repeated Lock");

    ensureDeactivated(kiranScreenSaverProxy);
}

// 路径 4：认证框已显示时重复 Lock，应保持幂等
void TestScreenSaver::testRepeatedLockWhenLockerShown()
{
    ensureDeactivated(kiranScreenSaverProxy);

    QSignalSpy activeSpy(kiranScreenSaverProxy, &KiranScreenSaverProxy::ActiveChanged);
    kiranScreenSaverProxy->Lock();
    QVERIFY2(activeSpy.wait(DEFAULT_TIMEOUT), "Failed to wait for ActiveChanged signal");
    QVERIFY2(waitForDbusProcessed(kiranScreenSaverProxy), "Lock request was not processed by the daemon");
    QVERIFY2(waitForLockerShown(true), "locker was not shown after first Lock");

    QWidget* lockerBefore = findLockerWidget();
    QVERIFY2(lockerBefore != nullptr, "locker widget missing after first Lock");

    QSignalSpy repeatSpy(kiranScreenSaverProxy, &KiranScreenSaverProxy::ActiveChanged);
    kiranScreenSaverProxy->Lock();
    QVERIFY2(waitForDbusProcessed(kiranScreenSaverProxy), "repeated Lock request was not processed by the daemon");

    QVERIFY2(repeatSpy.count() == 0, "repeated Lock emitted unexpected ActiveChanged");
    QCOMPARE(findLockerWidget(), lockerBefore);
    QVERIFY2(waitForLockerShown(true), "locker is no longer shown after repeated Lock");
    QVERIFY2(kiranScreenSaverProxy->GetActive().value(), "repeated Lock left screen unlocked");
    QVERIFY2(queryKeyboardGrabStatus() == XCB_GRAB_STATUS_ALREADY_GRABBED,
             "keyboard grab was released by repeated Lock");

    Window* window = findBackgroundWindow();
    QVERIFY2(window != nullptr, "screensaver window disappeared");
    QTest::keyClick(window, Qt::Key_A);
    QTest::qWait(300);
    QVERIFY2(kiranScreenSaverProxy->GetActive().value(),
             "key press dismissed the locked screen");

    ensureDeactivated(kiranScreenSaverProxy);
}

void TestScreenSaver::testIdleCancelTimerDoesNotReleaseNewGrab()
{
    ensureDeactivated(kiranScreenSaverProxy);
    QVERIFY2(!kiranScreenSaverProxy->GetActive().value(),
             "screen manager must be inactive before idle notice regression");

    // 取消预告安排 500ms releaseGrab，随后新预告立即建立 Grab；旧回调不得释放新 Grab。
    QVERIFY(invokeIdleNotice(manager, false));

    QVERIFY(invokeIdleNotice(manager, true));
    QVERIFY2(queryKeyboardGrabStatus() == XCB_GRAB_STATUS_ALREADY_GRABBED,
             "new idle notice did not establish the expected keyboard grab");

    QTest::qWait(650);
    QVERIFY2(queryKeyboardGrabStatus() == XCB_GRAB_STATUS_ALREADY_GRABBED,
             "stale 500ms cancel callback released the new cycle grab");

    // 当前这次取消仍应在延迟后释放 Grab。
    QVERIFY(invokeIdleNotice(manager, false));
    QTest::qWait(650);
    xcb_flush(QX11Info::connection());
    QVERIFY2(queryKeyboardGrabStatus() != XCB_GRAB_STATUS_ALREADY_GRABBED,
             "current idle cancellation did not release the grab");

    Grab::getInstance()->releaseGrab();
}
}  // namespace ScreenSaver
}  // namespace Kiran

int main(int argc, char* argv[])
{
    // klog_qt5_init 在构造 QApplication 之前调用，此时 applicationName() 为空；
    // 旧版 klog 会因空程序名导致 zlog_init 失败，因此显式使用固定名称
    klog_qt5_init(QString(),
                  "kylinsec-session",
                  "kiran-screensaver",
                  QStringLiteral("kiran-screensaver"));

    QLoggingCategory::setFilterRules("*.debug=false\n"
                                     "*.info=false\n"
                                     "*.warning=false\n"
                                     "*.critical=true");

    bool showHelp = false;
    for (int i = 1; i < argc; ++i)
    {
        QString arg = argv[i];
        if (arg == "--help" || arg == "-h" || arg == "help")
        {
            showHelp = true;
        }
    }

    if (!showHelp)
    {
        TestUtils::initMemoryGSettings();
        if (!XephyrProcess::initXephyr())
        {
            qCritical() << "Failed to init xephyr";
            return EXIT_FAILURE;
        }

        if (!DBusSession::initDBusSession())
        {
            qCritical() << "Failed to create dbus session";
            return EXIT_FAILURE;
        }
    }

    QApplication app(argc, argv);
    Kiran::ScreenSaver::TestScreenSaver testScreenSaver;
    return QTest::qExec(&testScreenSaver, argc, argv);
}
