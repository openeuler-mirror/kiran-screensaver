/**
 * Copyright (c) 2026 KylinSec Co., Ltd.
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

#ifndef KIRAN_SCREENSAVER_TEST_DYNAMIC_BACKGROUND_H_
#define KIRAN_SCREENSAVER_TEST_DYNAMIC_BACKGROUND_H_

#include <QColor>
#include <QObject>
#include <QString>
#include <QTemporaryDir>

namespace Kiran
{
namespace ScreenSaver
{
class DynamicBackgroundTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();
    void cleanup();

    void testStaticActivationDoesNotCapture();
    void testStaticLockPreparesBeforeLockerIsShown();
    void testStaticCyclesPrepareEachTime();
    void testFastDeactivateRestoresFade();
    void testDynamicSuccessAndFallback();
    void testDynamicProcessorStartFailureKeepsActivation();
    void testConfigAppliesNextCycle();
    void testNoRecaptureOnLockerSwitch();
    void testWallpaperChangeDoesNotReplaceFixedImage();
    void testStaleResultAfterDeactivate();
    void testScreenInvalidation();
    void testHotplugWhileActive();
    void testMultiScreenDynamicEligibility();
    void testDynamicBackgroundActivation();
    void testCoverageLifecycle();
    void testDisplayModeChange();

private:
    QString createWallpaper(const QString& name, const QColor& color);
    void setDynamicSettings(bool enabled, int radius);
    void setWallpaper(const QString& path);

    QTemporaryDir m_tempDir;
    QString m_originalBackground;
    bool m_originalDynamicEnabled = false;
    int m_originalDynamicRadius = 35;
    QString m_wallpaperA;
    QString m_wallpaperB;
};
}  // namespace ScreenSaver
}  // namespace Kiran

#endif  // KIRAN_SCREENSAVER_TEST_DYNAMIC_BACKGROUND_H_
