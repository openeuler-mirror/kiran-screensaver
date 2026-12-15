/**
 * Copyright (c) 2020 ~ 2021 KylinSec Co., Ltd.
 * kiran-screensaver is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *          http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 *
 * Author:     liuxinhao <liuxinhao@kylinos.com.cn>
 */
#include "screen-manager.h"
#include "animation-define.h"
#include "background-coordinator.h"
#include "background-processor.h"
#include "fade.h"
#include "grab.h"
#include "kiran_appearance_proxy.h"
#include "locker-interface.h"
#include "plugin-interface.h"
#include "prefs.h"
#include "screen-capture.h"
#include "screensaver/screensaver-factory.h"
#include "visibility-monitor.h"
#include "window.h"

#include <qt5-log-i.h>
#include <sys/stat.h>
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGSettings>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QPluginLoader>
#include <QScreen>
#include <QSet>
#include <QStateMachine>
#include <QTimer>

#include <utility>

#include "config.h"

using namespace Kiran::ScreenSaver;

#define KIRAN_APPEARANCE_SERVICE "com.kylinsec.Kiran.SessionDaemon.Appearance"
#define KIRAN_APPEARANCE_PATH "/com/kylinsec/Kiran/SessionDaemon/Appearance"

namespace
{
// 解锁框插件路径由用户可写的配置项提供，加载前必须校验，
// 否则任意用户可执行文件都会被加载进锁屏进程
bool isTrustedLockerPluginPath(const QString &path, QString *rejectReason)
{
    QFileInfo fileInfo(path);
    if (!fileInfo.exists())
    {
        *rejectReason = "file not exist";
        return false;
    }

    // 先解析符号链接再比对前缀，避免以软链接形式指向插件目录之外
    const QString canonicalPath = fileInfo.canonicalFilePath();
    if (canonicalPath.isEmpty())
    {
        *rejectReason = "can't resolve canonical path";
        return false;
    }

    const QString pluginDir = QString(SCREENSAVER_PLUGIN_DIR) + "/";
    if (!canonicalPath.startsWith(pluginDir))
    {
        *rejectReason = QString("not in plugin dir %1").arg(SCREENSAVER_PLUGIN_DIR);
        return false;
    }

    struct stat fileStat;
    if (::stat(QFile::encodeName(canonicalPath).constData(), &fileStat) != 0)
    {
        *rejectReason = "can't stat file";
        return false;
    }

    if (!S_ISREG(fileStat.st_mode))
    {
        *rejectReason = "not a regular file";
        return false;
    }

    if (fileStat.st_uid != 0)
    {
        *rejectReason = "not owned by root";
        return false;
    }

    if (fileStat.st_mode & (S_IWGRP | S_IWOTH))
    {
        *rejectReason = "writable by group or others";
        return false;
    }

    return true;
}

QString defaultLockerPluginPath()
{
    return QString(SCREENSAVER_PLUGIN_DIR) + "/libkiran-screensaver-dialog.so";
}

}  // namespace

ScreenManager::ScreenManager(Fade *fade, QObject *parent)
    : ScreenManager(fade, ScreenCapture::capture,
                    std::unique_ptr<BackgroundProcessor>(new BackgroundProcessor), parent)
{
}

ScreenManager::ScreenManager(Fade *fade,
                             CaptureFunction capture,
                             std::unique_ptr<BackgroundProcessor> processor,
                             QObject *parent)
    : QObject(parent),
      m_prefs(Prefs::getInstance()),
      m_fade(fade),
      m_visibilityMonitor(VisibilityMonitor::instance()),
      m_coordinator(new BackgroundCoordinator(m_prefs, std::move(capture), std::move(processor)))
{
    connect(m_coordinator.get(), &BackgroundCoordinator::backgroundReady,
            this, &ScreenManager::applyBackground);
    connect(m_visibilityMonitor, &VisibilityMonitor::restackedNeedRaise,
            this, &ScreenManager::raiseAllWindows);

    QApplication::instance()->installEventFilter(this);
}

ScreenManager::~ScreenManager()
{
    // 先断增删信号，避免拆除期进入热插拔处理
    disconnect(qApp, &QApplication::screenAdded, this, &ScreenManager::handleScreenAdded);
    disconnect(qApp, &QApplication::screenRemoved, this, &ScreenManager::handleScreenRemoved);

    // 先撤背景交付，再拆窗与监听，避免拆除期回调访问已释放对象
    m_coordinator->clearBackgrounds();
    clearScreens();
    m_coordinator.reset();
}

bool ScreenManager::init()
{
    // 加载解锁框插件
    QString lockerPluginPath = Prefs::getInstance()->getLockerPluginPath();

    // 拒绝不安全路径时回退默认插件，宁可恢复默认锁屏样式，也不加载不可信插件
    QString rejectReason;
    if (!isTrustedLockerPluginPath(lockerPluginPath, &rejectReason))
    {
        const QString fallbackPath = defaultLockerPluginPath();
        KLOG_WARNING() << "refuse to load locker plugin from" << lockerPluginPath
                       << ", reason:" << rejectReason
                       << ", fallback to" << fallbackPath;
        lockerPluginPath = fallbackPath;
    }

    QPluginLoader pluginLoader(lockerPluginPath);
    if (!pluginLoader.load())
    {
        KLOG_ERROR() << "can't load plugin:" << pluginLoader.errorString();
        m_lockerPluginInterface = nullptr;
        return false;
    }

    KLOG_DEBUG() << "load" << pluginLoader.fileName() << "succeed!";

    // 加载成功的 Qt 插件未必实现了解锁框接口，未判空会导致锁屏进程崩溃，
    // 进程由会话管理拉起后处于空闲态、不会恢复锁屏，等同于锁屏失效
    PluginInterface *pluginInterface = qobject_cast<PluginInterface *>(pluginLoader.instance());
    if (pluginInterface == nullptr)
    {
        KLOG_ERROR() << "plugin is not a kiran-screensaver locker plugin:" << pluginLoader.fileName();
        pluginLoader.unload();
        m_lockerPluginInterface = nullptr;
        return false;
    }

    // 传入kiran-screensaver提供相关接口进行插件初始化
    int iRes = pluginInterface->init(this);
    if (iRes != 0)
    {
        KLOG_ERROR() << "init kiran screensaver plugin failed!" << iRes;
        pluginLoader.unload();
        m_lockerPluginInterface = nullptr;
        return false;
    }

    m_lockerPluginInterface = pluginInterface;

    return true;
}

bool ScreenManager::setActive(bool active)  // lock -> force && activate时不判断空闲锁屏(外部拉起锁屏)
{
    bool res = false;

    if (active)
    {
        res = activate();
    }
    else
    {
        res = deactivate();
    }

    KLOG_DEBUG() << "set screen manager:" << (active ? "activate" : "inactivate") << ":" << (res ? "succeeded" : "failed");
    return res;
}

bool ScreenManager::getActive()
{
    return m_active;
}

bool ScreenManager::setLockActive(bool lockActive)
{
    if (m_lockActive == lockActive)
    {
        QString debugTips = QString("trying to %1 locker,when locker is already %1").arg(lockActive ? "activate" : "inactivate");
        KLOG_DEBUG() << debugTips;
        return true;
    }

    KLOG_INFO() << (lockActive ? "activate" : "inactivate") << "locker...";

    if (lockActive)
    {
        if (!m_lockerPluginInterface)
        {
            KLOG_WARNING() << "activate locker failed,can't load locker plugin!";
            return false;
        }
        else
        {
            m_lockerInterface = m_lockerPluginInterface->createLocker();
            m_lockerInterface->setAnimationEnabled(m_prefs->getEnableAnimation());
            m_lockerInterface->setAnimationDelay(UNLOCK_DIALOG_FADE_IN_ANIMATION_DELAY_MS, UNLOCK_DIALOG_FADE_OUT_ANIMATION_DELAY_MS);
            m_lockerInterface->setAnimationDuration(UNLOCK_DIALOG_FADE_IN_ANIMATION_DURATION_MS, UNLOCK_DIALOG_FADE_OUT_ANIMATION_DURATION_MS);
            m_lockerInterface->setEnableSwitch(m_prefs->getCanUserSwitch());
            reparentAndGrab(m_currentWindow);
        }
    }
    else
    {
        delete m_lockerInterface;
        m_lockerInterface = nullptr;
        m_lockerVisible = false;
    }

    m_lockActive = lockActive;
    updateBlurRequests();
    return true;
};

bool ScreenManager::getLockActive() const
{
    return m_lockActive;
}

void ScreenManager::setLockVisible(bool lockVisible)
{
    if (m_lockerVisible == lockVisible)
    {
        return;
    }

    if (!m_lockActive && lockVisible)
    {
        // 锁定框还未激活,不能显示
        return;
    }

    m_lockerVisible = lockVisible;

    if (m_lockerVisible)
    {
        m_lockerInterface->fadeIn();
        if (m_screensaver)
            m_screensaver->setMaskState(false);
    }
    else
    {
        m_lockerInterface->fadeOut();
        if (m_screensaver)
            m_screensaver->setMaskState(true);
    }

    updateBlurRequests();
}

bool ScreenManager::getLockVisible()
{
    return m_lockerVisible;
}

bool Kiran::ScreenSaver::ScreenManager::getScreenSaverActive() const
{
    return m_screenSaverActive;
}

void Kiran::ScreenSaver::ScreenManager::setScreenSaverActive(bool active)
{
    if (m_screenSaverActive == active)
    {
        QString debugTips = QString("trying to %1 screensaver,when screensaver is already %1").arg(active ? "activate" : "inactivate");
        KLOG_DEBUG() << debugTips;
        return;
    }

    KLOG_INFO() << (active ? "activate" : "inactivate") << "screensaver...";

    if (active)
    {
        m_screensaver = ScreensaverFactory::createScreensaver(m_prefs->getScreensaverTheme(), m_prefs->getEnableAnimation());
        moveContentToWindow(m_currentWindow);
    }
    else
    {
        delete m_screensaver;
        m_screensaver = nullptr;
    }

    m_screenSaverActive = active;
    return;
}

void ScreenManager::handleScreenAdded(QScreen *screen)
{
    if (!m_active || screen == nullptr)
        return;

    const ScreenState &state = registerScreen(screen);
    const ScreenToken token = state.info.token;
    const QSize targetSize = state.info.geometry.size();
    Window *newWindow = createWindowForScreen(screen);
    if (newWindow == nullptr)
    {
        m_coordinator->forgetScreen(token);
        return;
    }

    // 先建立覆盖窗的安全底，再同步准备并应用本轮静态背景。
    const BackgroundData background = m_coordinator->prepareStaticBackground(token, targetSize);
    newWindow->applyBackground(background);

    if (m_currentWindow == nullptr)
    {
        moveContentToWindow(newWindow);
    }
}

void ScreenManager::handleScreenRemoved(QScreen *screen)
{
    if (!m_active)
    {
        return;
    }

    // 先撤该屏背景资格，再注销本地状态与窗口
    const auto state = m_screenStates.constFind(screen);
    if (state != m_screenStates.constEnd())
    {
        m_coordinator->forgetScreen(state->info.token);
    }

    removeScreen(screen);
}

Window *ScreenManager::createWindowForScreen(QScreen *screen, const BackgroundData *initial)
{
    if (screen == nullptr)
        return nullptr;

    const auto existing = m_screenStates.constFind(screen);
    if (existing == m_screenStates.constEnd())
        return nullptr;
    if (existing.value().window != nullptr)
        return existing.value().window;

    const ScreenToken token = existing.value().info.token;
    QElapsedTimer timer;
    timer.start();
    auto window = new Window(m_prefs->getEnableAnimation(), screen);
    connect(window, &Window::mouseEnter, this, &ScreenManager::handleWindowMouseEnter);
    m_screenStates[screen].window = window;

    KLOG_DEBUG() << "create window for screen:" << window->objectName()
                 << screen->name() << screen->geometry() << "dpr" << screen->devicePixelRatio();

    if (initial != nullptr)
        window->applyBackground(*initial);
    m_visibilityMonitor->monitor(window->winId());

    window->show();
    window->raise();

    KLOG_INFO() << "background window_created"
                << "token" << token
                << "size" << window->size()
                << "elapsed_ms" << timer.elapsed();

    return window;
}

void ScreenManager::removeScreen(QScreen *screen)
{
    auto iter = m_screenStates.find(screen);
    if (iter == m_screenStates.end())
        return;

    // 先注销屏幕，避免资源释放期间的同步回调访问已失效状态。
    Window *window = iter->window;
    m_screenStates.erase(iter);
    screen->disconnect(this);

    if (window == nullptr)
        return;

    if (m_currentWindow == window)
        moveContentToDefaultWindow();

    m_visibilityMonitor->unmonitor(window->winId());
    delete window;
}

void ScreenManager::raiseAllWindows()
{
    for (auto it = m_screenStates.constBegin(); it != m_screenStates.constEnd(); ++it)
    {
        if (it.value().window != nullptr)
            it.value().window->raiseDelay();
    }
}

bool ScreenManager::activate()
{
    if (m_active)
    {
        KLOG_ERROR() << "trying to activate screen manager,when is already activate";
        return false;
    }

    // 入口一次记录本轮配置与规模，内存不足时据最后一条日志定位阶段
    QElapsedTimer timer;
    timer.start();
    KLOG_INFO() << "background activation_begin"
                << "screens" << QGuiApplication::screens().size()
                << "dynamic" << m_prefs->getDynamicBackgroundEnabled()
                << "radius" << m_prefs->getDynamicBackgroundBlurRadius()
                << "factor" << m_prefs->getDynamicBackgroundDownsampleFactor();

    // 先 prepareScreens 再 createWindows；主线程同步且不重入事件循环，增删不会在建窗途中同步分发
    const QHash<ScreenToken, BackgroundData> backgrounds = prepareScreens();
    createWindows(backgrounds);

    int windows = 0;
    for (auto it = m_screenStates.constBegin(); it != m_screenStates.constEnd(); ++it)
    {
        if (it.value().window != nullptr)
            ++windows;
    }
    KLOG_INFO() << "background activation_windows_ready"
                << "screens" << windows
                << "elapsed_ms" << timer.elapsed();

    const auto primaryState = m_screenStates.constFind(qApp->primaryScreen());
    m_currentWindow = primaryState == m_screenStates.constEnd() ? nullptr : primaryState.value().window;

    // 延迟复位 gamma；即便期间已快速解锁也须恢复
    QTimer::singleShot(500, this, [this]()
                       {
                           if (m_fade)
                               m_fade->reset();
                       });

    // 先置 active 再返回事件循环，保证初始数据应用后才消费精修结果
    m_active = true;
    return true;
}

void ScreenManager::createWindows(const QHash<ScreenToken, BackgroundData>& backgrounds)
{
    for (QScreen *screen : qApp->screens())
    {
        if (screen == nullptr)
            continue;

        const auto state = m_screenStates.constFind(screen);
        if (state == m_screenStates.constEnd())
            continue;

        const auto background = backgrounds.constFind(state->info.token);
        createWindowForScreen(screen,
                              background == backgrounds.constEnd() ? nullptr : &background.value());
    }
}

bool ScreenManager::deactivate()
{
    if (!m_active)
    {
        KLOG_ERROR() << "trying to deactivate screen manager,when is already deactivate";
        return false;
    }

    // 先断增删信号，避免清理期进入热插拔处理
    disconnect(qApp, &QApplication::screenAdded, this, &ScreenManager::handleScreenAdded);
    disconnect(qApp, &QApplication::screenRemoved, this, &ScreenManager::handleScreenRemoved);

    // 先撤销本轮背景请求并取消排队任务，再做解锁清理；普通解锁不等待工作线程
    m_coordinator->clearBackgrounds();
    // 快速解锁不能等 500ms 定时器，立即恢复可能已降低的 gamma
    if (m_fade)
        m_fade->reset();

    setLockActive(false);
    setScreenSaverActive(false);

    Grab::getInstance()->releaseGrab();

    clearScreens();

    m_active = false;
    return true;
}

void ScreenManager::clearScreens()
{
    // 整体拆除不迁移、不重新 Grab，须先失效当前内容窗指针
    m_currentWindow = nullptr;
    const QList<QScreen *> screens = m_screenStates.keys();
    for (QScreen *screen : screens)
        removeScreen(screen);
}

bool ScreenManager::eventFilter(QObject *watched, QEvent *event)
{
    /// 过滤全局事件，判断是否激活解锁框，或启用屏保盖住解锁框
    if (eventFilterActivate(watched, event))
    {
        return true;
    }

    /// 过滤全局时间，判断窗口Resize事件，调整窗口大小
    if (eventFilterCurrentWindowResize(watched, event))
    {
        return true;
    }

    return QObject::eventFilter(watched, event);
}

// NOTE:在事件过滤之中删除某些控件并且该控件同时是事件的接收者需要过滤该事件，避免崩溃
bool ScreenManager::eventFilterActivate(QObject *watched, QEvent *event)
{
    if (!m_active)
        return false;

    const QEvent::Type type = event->type();
    if (type != QEvent::MouseButtonPress && type != QEvent::KeyPress)
        return false;

    // 未进入锁定流程：按键和点击都表示请求取消屏保，交由 KSListener 执行退出
    if (!getLockActive())
    {
        emit sigReqDeactivated();
        return true;
    }

    const bool keyPress = (type == QEvent::KeyPress);
    // 屏保未激活时键盘不参与界面切换；该判断必须先于唤出逻辑，否则仅锁屏状态下按键会弹出认证框
    if (keyPress && !getScreenSaverActive())
        return false;

    // 已锁定但认证框隐藏：按键和点击都用于唤出认证框
    if (!getLockVisible())
    {
        setLockVisible(true);
        return true;
    }

    // 认证框已显示：鼠标点击不拦截，交给认证框自身处理
    if (!keyPress)
        return false;

    // 认证框已显示时仅 Esc 退回屏保；其余按键交给认证框输入密码
    auto keyEvent = dynamic_cast<QKeyEvent *>(event);
    if (keyEvent == nullptr || keyEvent->key() != Qt::Key_Escape)
        return false;

    setLockVisible(false);
    return true;
}

bool ScreenManager::eventFilterCurrentWindowResize(QObject *watched, QEvent *event)
{
    if ((watched != nullptr) && (watched == m_currentWindow) && (event->type() == QEvent::Resize))
    {
        auto resizeEvent = dynamic_cast<QResizeEvent *>(event);
        updateCurrentSubWindowGeometry(resizeEvent->size());
    }

    return false;
}

void ScreenManager::moveContentToWindow(Window *window)
{
    reparentAndGrab(window);
    updateBlurRequests();
}

void ScreenManager::moveContentToDefaultWindow()
{
    Window *replacement = nullptr;
    QScreen *primary = qApp->primaryScreen();
    for (auto candidate = m_screenStates.constBegin(); candidate != m_screenStates.constEnd(); ++candidate)
    {
        Window *candidateWindow = candidate.value().window;
        if (candidateWindow == nullptr)
            continue;

        if (candidate.key() == primary)
        {
            replacement = candidateWindow;
            break;
        }
        if (replacement == nullptr)
            replacement = candidateWindow;
    }
    moveContentToWindow(replacement);
}

bool ScreenManager::reparentAndGrab(Window *window)
{
    m_currentWindow = window;

    if (m_screensaver != nullptr)
    {
        m_screensaver->setParent(window);
        m_screensaver->setVisible(window != nullptr);
    }

    if (m_lockerInterface != nullptr)
    {
        m_lockerInterface->get_widget_ptr()->setParent(window);
        m_lockerInterface->get_widget_ptr()->setVisible(window != nullptr);
        m_lockerInterface->get_widget_ptr()->stackUnder(m_screensaver);
    }

    bool grabbed = false;
    if (m_currentWindow)
    {
        grabbed = Grab::getInstance()->grabWindow(m_currentWindow->winId(), false);
        if (!grabbed)
            KLOG_WARNING() << "grab to current window:" << m_currentWindow->objectName() << "failed!";
        updateCurrentSubWindowGeometry(window->size());
    }
    else
    {
        Grab::getInstance()->grabRoot(false);
    }

    return grabbed;
}

void ScreenManager::authenticationPassed()
{
    emit sigReqDeactivated();
}

void ScreenManager::updateCurrentSubWindowGeometry(QSize size)
{
    if (m_lockerInterface != nullptr)
    {
        m_lockerInterface->get_widget_ptr()->resize(size);
    }

    if (m_screensaver != nullptr)
    {
        m_screensaver->resize(size);
    }
}

void ScreenManager::handleWindowMouseEnter()
{
    Window *window = qobject_cast<Window *>(sender());
    moveContentToWindow(window);
}

void ScreenManager::updateBlurRequests()
{
    for (const auto& state : m_screenStates)
    {
        if (state.window != nullptr)
            state.window->setBlurBackground(m_lockerVisible && state.window == m_currentWindow);
    }
}

const ScreenManager::ScreenState &ScreenManager::registerScreen(QScreen *screen)
{
    auto it = m_screenStates.find(screen);
    if (it != m_screenStates.end())
        return it.value();

    ScreenState state;
    state.info = ScreenInfo::fromScreen(screen, m_nextScreenToken++);

    const auto onChanged = [this, screen]()
    {
        handleScreenPropertiesChanged(screen);
    };
    connect(screen, &QScreen::geometryChanged, this, onChanged);
    connect(screen, &QScreen::logicalDotsPerInchChanged, this, onChanged);

    KLOG_DEBUG() << "register screen" << state.info.token << screen->name();
    return m_screenStates.insert(screen, state).value();
}

Window *ScreenManager::windowForToken(ScreenToken token) const
{
    for (auto it = m_screenStates.constBegin(); it != m_screenStates.constEnd(); ++it)
    {
        if (it->info.token == token)
            return it.value().window;
    }
    return nullptr;
}

void ScreenManager::applyBackground(ScreenToken token, const BackgroundData &background)
{
    // 以窗口存在为交付边界；请求身份由 Coordinator 校验
    Window *window = windowForToken(token);
    if (window == nullptr)
        return;

    window->applyBackground(background);
}

void ScreenManager::handleScreenPropertiesChanged(QScreen *screen)
{
    auto state = m_screenStates.find(screen);
    if (state == m_screenStates.end())
        return;

    ScreenInfo &info = state->info;
    const ScreenInfo current = ScreenInfo::fromScreen(screen, info.token);
    const bool sizeChanged = current.geometry.size() != info.geometry.size() ||
                             !qFuzzyCompare(current.devicePixelRatio, info.devicePixelRatio);
    info = current;
    if (!m_active || !sizeChanged || !state->window)
        return;

    Window *window = state->window;
    const BackgroundData background =
        m_coordinator->prepareStaticBackground(info.token, info.geometry.size());
    window->applyBackground(background);
}

QHash<ScreenToken, BackgroundData> ScreenManager::prepareScreens()
{
    QList<ScreenInfo> infos;
    for (QScreen *screen : QGuiApplication::screens())
    {
        if (screen == nullptr)
            continue;

        infos.append(registerScreen(screen).info);
    }

    connect(qApp, &QApplication::screenAdded, this, &ScreenManager::handleScreenAdded);
    connect(qApp, &QApplication::screenRemoved, this, &ScreenManager::handleScreenRemoved);

    // 截图必须早于任何覆盖窗口建立
    return m_coordinator->prepareBackgrounds(infos);
}
