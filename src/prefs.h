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
#ifndef KIRAN_SCREENSAVER_SRC_PREFS_H_
#define KIRAN_SCREENSAVER_SRC_PREFS_H_

#include <QFileSystemWatcher>
#include <QGSettings>
#include <QObject>
#include <QSettings>
#include <QString>
#include <QVariant>
#include <QtGlobal>
#include "config.h"
#include "view/background-types.h"

/**
 * @brief: 提供kiran-screensaver相关配置项的获取与监控
 */
namespace Kiran
{
namespace ScreenSaver
{
class Prefs : public QObject
{
    Q_OBJECT
public:
    static Prefs* getInstance();
    ~Prefs() override;

private:
    Prefs(QObject* parent = nullptr);

public:
    bool init();

public:
    bool getIdleActivationLock() const;
    bool getIdleActivationScreensaver() const;
    bool getCanLogout() const;
    bool getCanUserSwitch() const;
    bool getEnableAnimation() const;
    bool getEnableDisplayIdleDimmed() const;
    bool getDynamicBackgroundEnabled() const;
    int getDynamicBackgroundBlurRadius() const;
    int getDynamicBackgroundDownsampleFactor() const;
    QString getScreensaverTheme() const;
    QString getLockerPluginPath() const;
    QString getLockScreenBackground() const;

    // 将任意配置值规范为合法的动态模糊半径，非法或越界时回退到默认值
    static int normalizeBlurRadius(const QVariant& value);
    // 将任意配置值规范为合法的降采样倍率，非法或越界时回退到默认值
    static int normalizeDownsampleFactor(const QVariant& value);

signals:
    void idleActivationLockChanged();
    void idleActivationScrensaverChanged();
    void enableIdleDimmedChanged();
    void lockScreenBackgroundChanged(const QString& backgroundPath);

private:
    void setIdleActivationLock(bool idleActivationLock);
    void setCanLogout(bool canLogout);
    void setCanUserSwitch(bool canUserSwitch);
    void setEnableAnimation(bool enableAnimation);
    void fillMissingFromIni();
    void setupIniFileWatcher();
    void handleIniFileChanged();
    void loadDynamicBackgroundFromIni();

private slots:
    void handleGSettingsChanged(const QString& key);
    void handlePowerGSettingsChanged(const QString& key);
    void handleAppearanceGSettingsChanged(const QString& key);

private:
    bool isInited = false;
    QGSettings* m_screensaverSettings = nullptr;
    QGSettings* m_powerSettings = nullptr;
    QGSettings* m_appearanceSettings = nullptr;
    bool m_splitScreensaverAndLock = false;   // 是否拆分空闲锁定以及屏保配置
    bool m_idleActivationLock = true;         // 空闲时是否锁定/屏保
    bool m_idleActivationScreensaver = true;  // 空闲时是否锁定
    bool m_enableDisplayIdleDimmed = false;   // 空闲时是否启用屏幕变暗
    bool m_dynamicBackgroundEnabled;          // 是否启用动态模糊背景，构造函数按统一默认值初始化
    int m_dynamicBackgroundBlurRadius;        // 动态模糊半径，构造函数按统一默认值初始化
    int m_dynamicBackgroundDownsampleFactor;  // 动态模糊降采样倍率，构造函数按统一默认值初始化
    bool m_canLogout = false;                 // 是否允许注销
    bool m_canUserSwitch = false;              // 是否允许用户切换
    bool m_enableAnimation = false;           // 是否启用动画
    QString m_lockerPluginPath;               // 解锁框插件位置
    QString m_screensaverTheme;               // 屏保主题
    QString m_lockScreenBackground;           // 锁屏背景路径

    // 用于低版本系统没有gsettings的场景，使用ini配置兜底
    QSettings* m_screensaverSettingsIni = nullptr;
    QFileSystemWatcher* m_iniFileWatcher = nullptr;
};
}  // namespace ScreenSaver
}  // namespace Kiran
#endif  // KIRAN_SCREENSAVER_SRC_PREFS_H_
