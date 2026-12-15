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

#ifndef KIRAN_SCREENSAVER_SRC_SCREEN_MANAGER_KS_SCREEN_MANAGER_H_
#define KIRAN_SCREENSAVER_SRC_SCREEN_MANAGER_KS_SCREEN_MANAGER_H_

#include <QHash>
#include <QObject>
#include <QRect>

#include <memory>

#include "background-types.h"
#include "interface.h"
#include "screen-capture.h"

class QScreen;
class QGSettings;
class QStateMachine;
class KiranAppearance;
namespace Kiran
{
namespace ScreenSaver
{
class Window;
class Fade;
class ScreensaverBase;
class Prefs;
class PluginInterface;
class LockerInterface;
class VisibilityMonitor;
class BackgroundProcessor;
class BackgroundCoordinator;
class ScreenManager : public QObject, public Interface
{
    Q_OBJECT
public:
    ScreenManager(Fade* fade,
                  QObject* parent = nullptr);
    ScreenManager(Fade* fade,
                  CaptureFunction capture,
                  std::unique_ptr<BackgroundProcessor> processor,
                  QObject* parent = nullptr);
    ~ScreenManager() override;

    // 　初始化加载相关插件，失败时返回 false 由调用者中止启动
    bool init();

    // 　提供接口给解锁框插件调用,传达解锁框认证成功的消息
    void authenticationPassed() override;

    // 全局事件过滤器
    // 处理解锁框激活或非激活
    // 处理窗口大小Resize事件
    bool eventFilter(QObject* watched, QEvent* event) override;

public:
    // 激活状态 (标志背景窗口和屏保是否被创建)
    bool setActive(bool visible);
    bool getActive();

    // 锁定框激活状态 (标志锁定框时候被创建)
    bool setLockActive(bool lockActive);
    bool getLockActive() const;

    // 锁定框是否可见
    void setLockVisible(bool lockVisible);
    bool getLockVisible();

    // 屏保层激活状态
    bool getScreenSaverActive() const;
    // 设置屏保层激活状态
    void setScreenSaverActive(bool active);

signals:
    // 向外发送deactivate请求
    void sigReqDeactivated();

private:

    // 事件过滤激活或非激活解锁框事件
    bool eventFilterActivate(QObject* watched, QEvent* event);
    // 事件过滤当前窗口resize事件
    bool eventFilterCurrentWindowResize(QObject* watched, QEvent* event);

    // 更新当前窗子窗口(屏保和解锁款)大小
    void updateCurrentSubWindowGeometry(QSize size);
    // 将屏保与解锁框迁到指定覆盖窗；window 为空则 detach 并 grabRoot
    void moveContentToWindow(Window* window);
    // 主屏优先挑选接替窗并迁移内容；无可用窗则 detach
    void moveContentToDefaultWindow();
    bool reparentAndGrab(Window* window);

    bool activate();
    void createWindows(const QHash<ScreenToken, BackgroundData>& backgrounds);

    // 为已登记屏幕创建覆盖窗并上屏；initial 为空时保持安全底色，由调用方后续准备背景
    Window* createWindowForScreen(QScreen* screen, const BackgroundData* initial = nullptr);
    // 注销单屏：断属性监听、释放覆盖窗；不访问 Coordinator
    void removeScreen(QScreen* screen);
    // 整体拆除：先清空当前内容窗指针，清理期不迁移、不重新 Grab
    void clearScreens();
    // 应 VisibilityMonitor 要求抬升已建覆盖窗
    void raiseAllWindows();

    bool deactivate();

    // 按「锁定框可见且为本内容窗」同步各覆盖窗模糊层
    void updateBlurRequests();

    // 本轮激活内屏幕身份不变；参数变化时刷新下方快照
    struct ScreenState
    {
        ScreenInfo info;
        // 覆盖窗；空表示已登记尚未建窗或窗已释放
        Window* window = nullptr;
    };

    // 登记屏幕并返回 ScreenState；调用方保证非空
    // 首次：分配 token，获取几何及 DPR 快照，并建立属性监听
    // 已登记：复用，不刷新快照、不重复连接；返回引用勿跨事件循环持有
    const ScreenState& registerScreen(QScreen* screen);
    Window* windowForToken(ScreenToken token) const;
    void applyBackground(ScreenToken token, const BackgroundData& background);
    // 登记当前屏、连接增删信号并准备本轮背景（截图须早于建窗）；不建窗
    QHash<ScreenToken, BackgroundData> prepareScreens();

private slots:
    // 属性变化按名触发（含测试），故保留为槽
    void handleScreenPropertiesChanged(QScreen* screen);
    void handleScreenAdded(QScreen* screen);
    void handleScreenRemoved(QScreen* screen);
    void handleWindowMouseEnter();

private:
    // kiran-screensaver配置项
    Prefs* m_prefs = nullptr;

    // 屏幕淡出接口实现
    Fade* m_fade = nullptr;
    // 是否激活(屏幕上是否存在窗口)
    bool m_active = false;
    // 解锁框是否激活
    bool m_lockActive = false;
    // 解锁框是否可见
    bool m_lockerVisible = false;
    // 屏保层是否激活
    bool m_screenSaverActive = false;

    // 屏幕身份、参数快照与覆盖窗
    QHash<QScreen*, ScreenState> m_screenStates;
    // token 单调分配；0 无效，已分配不复用
    ScreenToken m_nextScreenToken = 1;
    // 当前显示内容的背景窗口
    Window* m_currentWindow = nullptr;
    // 屏保界面
    ScreensaverBase* m_screensaver = nullptr;
    // 解锁框界面
    PluginInterface* m_lockerPluginInterface = nullptr;
    LockerInterface* m_lockerInterface = nullptr;

    // 窗口可见性监听(单例)，覆盖窗口被遮挡时要求重新抬升
    VisibilityMonitor* m_visibilityMonitor = nullptr;
    std::unique_ptr<BackgroundCoordinator> m_coordinator;
};
}  // namespace ScreenSaver
}  // namespace Kiran

#endif  // KIRAN_SCREENSAVER_SRC_SCREEN_MANAGER_KS_SCREEN_MANAGER_H_
