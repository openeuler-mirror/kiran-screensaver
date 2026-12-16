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

#include "test-dynamic-background.h"

#include "common/dbus-session.h"
#include "common/test-utils.h"
#include "common/xephyr-process.h"
#include "fade-interface.h"
#include "fade.h"
#include "kiran_screensaver_proxy.h"
#include "manager.h"
#include "prefs.h"
#include "screensaver/screensaver-base.h"
#include "view/background-processor.h"
#include "view/background-types.h"
#include "view/screen-capture.h"
#include "view/screen-manager.h"
#include "view/window.h"

#include <qt5-log-i.h>

#include <QApplication>
#include <QColor>
#include <QDir>
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusReply>
#include <QElapsedTimer>
#include <QGSettings>
#include <QGraphicsOpacityEffect>
#include <QImage>
#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QPainter>
#include <QPixmap>
#include <QProcess>
#include <QScreen>
#include <QSignalSpy>
#include <QTest>
#include <QThread>
#include <QVariantAnimation>
#include <QWaitCondition>
#include <QWidget>

#include <xcb/xcb.h>

#include <cstdio>
#include <functional>
#include <memory>

namespace Kiran
{
namespace ScreenSaver
{
namespace
{
const char kScreensaverSchema[] = "com.kylinsec.kiran.screensaver";
const char kAppearanceSchema[] = "com.kylinsec.kiran.appearance";
const char kDynamicEnabledKey[] = "dynamic-background-enabled";
const char kDynamicRadiusKey[] = "dynamic-background-blur-radius";
const char kLockScreenBackgroundKey[] = "lock-screen-background";

const QColor kPatternRed(235, 24, 24);
const QColor kPatternGreen(24, 215, 24);
const QColor kPatternBlue(24, 24, 225);
const QColor kPatternYellow(225, 215, 24);
const QColor kPatternMagenta(240, 24, 240);
const QColor kPatternCyan(24, 240, 240);
const QColor kPatternCheckerDark(16, 16, 16);
const QColor kPatternCheckerLight(239, 239, 239);

QRect checkerProbeRect(const QSize& size)
{
    return QRect(qRound(size.width() * 0.65), qRound(size.height() * 0.15),
                 qRound(size.width() * 0.20), qRound(size.height() * 0.20));
}

// 1/16 粗图中每个块约 1px，放大后边缘平滑；1/4 精图中约 4px，仍保留强边缘。
const int kCheckerBlockSize = 16;

QImage makePatternImage(const QSize& size, int captureIndex)
{
    if (!size.isValid())
        return QImage();

    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    if (image.isNull())
        return QImage();

    image.fill(Qt::black);
    QPainter painter(&image);
    const int halfWidth = size.width() / 2;
    const int halfHeight = size.height() / 2;
    painter.fillRect(QRect(0, 0, halfWidth, halfHeight), kPatternRed);
    painter.fillRect(QRect(halfWidth, 0, size.width() - halfWidth, halfHeight), kPatternGreen);
    painter.fillRect(QRect(0, halfHeight, halfWidth, size.height() - halfHeight), kPatternBlue);
    painter.fillRect(QRect(halfWidth, halfHeight,
                           size.width() - halfWidth, size.height() - halfHeight),
                     kPatternYellow);

    // 高频棋盘用于区分粗图与精图：粗图放大后边缘平滑，精图仍保留强边缘。
    const QRect checker = checkerProbeRect(size);
    const int block = kCheckerBlockSize;
    for (int y = checker.top(); y < checker.bottom(); y += block)
    {
        for (int x = checker.left(); x < checker.right(); x += block)
        {
            const bool light = ((x / block) + (y / block)) % 2 == 0;
            painter.fillRect(QRect(x, y,
                                   qMin(block, checker.right() - x),
                                   qMin(block, checker.bottom() - y)),
                             light ? kPatternCheckerLight : kPatternCheckerDark);
        }
    }

    // 每次捕获改变中心标记，便于验证旧代结果没有写入新周期窗口。
    const QColor marker = captureIndex % 2 == 0 ? kPatternCyan : kPatternMagenta;
    const int markerWidth = qMax(8, size.width() / 16);
    const int markerHeight = qMax(8, size.height() / 16);
    painter.fillRect(QRect((size.width() - markerWidth) / 2,
                           (size.height() - markerHeight) / 2,
                           markerWidth, markerHeight),
                     marker);
    painter.end();

    image.setDevicePixelRatio(1.0);
    return image;
}

struct CheckerContrast
{
    int dark = 0;
    int bright = 0;
    int strongEdges = 0;
};

CheckerContrast checkerContrast(const QImage& image, const QRect& region)
{
    CheckerContrast contrast;
    if (image.isNull() || region.isEmpty())
        return contrast;

    const QRect sample = region.intersected(image.rect());
    for (int y = sample.top(); y <= sample.bottom(); ++y)
    {
        const QRgb* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = sample.left(); x <= sample.right(); ++x)
        {
            const int luma = qGray(line[x]);
            if (luma < 48)
                ++contrast.dark;
            else if (luma > 207)
                ++contrast.bright;
            if (x < sample.right() && qAbs(qGray(line[x + 1]) - luma) > 24)
                ++contrast.strongEdges;
        }
    }
    return contrast;
}

QColor colorAt(const QImage& image, qreal xFraction, qreal yFraction)
{
    if (image.isNull())
        return QColor();

    const int x = qBound(0, qRound(image.width() * xFraction), image.width() - 1);
    const int y = qBound(0, qRound(image.height() * yFraction), image.height() - 1);
    return image.pixelColor(x, y);
}

void waitForWindowReveal(Window* window)
{
    if (window == nullptr)
        return;

    // 固定图首次上屏有短过渡；渲染断言读取稳定后的最终背景
    for (QVariantAnimation* animation : window->findChildren<QVariantAnimation*>())
    {
        QElapsedTimer timer;
        timer.start();
        while (animation->state() != QAbstractAnimation::Stopped &&
               timer.elapsed() < 2000)
        {
            QTest::qWait(10);
        }
    }
    QCoreApplication::processEvents();
}

QImage renderBackground(Window* window)
{
    if (window == nullptr || window->size().isEmpty())
        return QImage();

    waitForWindowReveal(window);

    QImage image(window->size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    window->render(&image, QPoint(), QRegion(), QWidget::DrawWindowBackground);
    return image;
}

Window* findBackgroundWindow()
{
    for (QWidget* widget : QApplication::topLevelWidgets())
    {
        auto window = qobject_cast<Window*>(widget);
        if (window != nullptr && window->isVisible())
            return window;
    }
    return nullptr;
}

QList<Window*> findBackgroundWindows()
{
    QList<Window*> windows;
    for (QWidget* widget : QApplication::topLevelWidgets())
    {
        auto window = qobject_cast<Window*>(widget);
        if (window != nullptr && window->isVisible())
            windows.append(window);
    }
    return windows;
}

QWidget* findLockerWidget()
{
    for (Window* window : findBackgroundWindows())
    {
        for (QObject* child : window->children())
        {
            auto widget = qobject_cast<QWidget*>(child);
            if (widget != nullptr && qobject_cast<ScreensaverBase*>(widget) == nullptr)
                return widget;
        }
    }
    return nullptr;
}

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
            return true;
        QTest::qWait(50);
    }
    return false;
}

bool waitForDbusProcessed(KiranScreenSaverProxy* proxy)
{
    auto reply = proxy->GetActive();
    reply.waitForFinished();
    return !reply.isError();
}

QColor rootWindowColor(QScreen* screen, qreal xFraction, qreal yFraction)
{
    if (screen == nullptr || screen->size().isEmpty())
        return QColor();

    const QSize size = screen->size();
    const int x = qBound(0, qRound(size.width() * xFraction), size.width() - 1);
    const int y = qBound(0, qRound(size.height() * yFraction), size.height() - 1);
    const QPixmap pixmap = screen->grabWindow(0, x, y, 1, 1);
    const QImage image = pixmap.toImage();
    return image.isNull() ? QColor() : image.pixelColor(0, 0);
}

int colorDistance(const QColor& left, const QColor& right)
{
    return qMax(qAbs(left.red() - right.red()),
                qMax(qAbs(left.green() - right.green()),
                     qAbs(left.blue() - right.blue())));
}

bool waitForRootColorChange(QScreen* screen, qreal xFraction, qreal yFraction,
                            const QColor& baseline, int threshold,
                            QElapsedTimer& timer, qint64 timeoutMs, qint64* elapsedMs)
{
    while (timer.elapsed() < timeoutMs)
    {
        QTest::qWait(1);
        const QColor sample = rootWindowColor(screen, xFraction, yFraction);
        if (!sample.isValid())
            continue;
        if (colorDistance(sample, baseline) >= threshold)
        {
            if (elapsedMs != nullptr)
                *elapsedMs = timer.elapsed();
            return true;
        }
    }
    return false;
}

bool waitForRootColorChange(QScreen* screen, qreal xFraction, qreal yFraction,
                            const QColor& baseline, int threshold, qint64 timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    return waitForRootColorChange(screen, xFraction, yFraction, baseline, threshold,
                                  timer, timeoutMs, nullptr);
}

bool waitForRootColorNear(QScreen* screen, qreal xFraction, qreal yFraction,
                          const QColor& expected, int threshold, qint64 timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs)
    {
        QTest::qWait(1);
        const QColor sample = rootWindowColor(screen, xFraction, yFraction);
        if (sample.isValid() && colorDistance(sample, expected) < threshold)
            return true;
    }
    return false;
}

bool waitForRootColorNear(QScreen* screen, qreal xFraction, qreal yFraction,
                          const QColor& expected, int threshold,
                          QElapsedTimer& timer, qint64 timeoutMs, qint64* elapsedMs)
{
    while (timer.elapsed() < timeoutMs)
    {
        QTest::qWait(1);
        const QColor sample = rootWindowColor(screen, xFraction, yFraction);
        if (!sample.isValid())
            continue;
        if (colorDistance(sample, expected) < threshold)
        {
            if (elapsedMs != nullptr)
                *elapsedMs = timer.elapsed();
            return true;
        }
    }
    return false;
}

int queryKeyboardGrabStatus()
{
    xcb_connection_t* connection = xcb_connect(nullptr, nullptr);
    if (connection == nullptr || xcb_connection_has_error(connection))
    {
        if (connection != nullptr)
            xcb_disconnect(connection);
        return -1;
    }

    xcb_screen_iterator_t screenIter = xcb_setup_roots_iterator(xcb_get_setup(connection));
    auto cookie = xcb_grab_keyboard(connection, true, screenIter.data->root,
                                    XCB_CURRENT_TIME, XCB_GRAB_MODE_ASYNC,
                                    XCB_GRAB_MODE_ASYNC);
    xcb_grab_keyboard_reply_t* reply = xcb_grab_keyboard_reply(connection, cookie, nullptr);
    const int status = reply != nullptr ? reply->status : -1;
    if (reply != nullptr)
    {
        free(reply);
        if (status == XCB_GRAB_STATUS_SUCCESS)
            xcb_ungrab_keyboard(connection, XCB_CURRENT_TIME);
    }
    xcb_flush(connection);
    xcb_disconnect(connection);
    return status;
}

bool setDisplayMode(const QSize& size)
{
    if (!size.isValid() || size.isEmpty())
        return false;

    QProcess xrandr;
    xrandr.start(QStringLiteral("xrandr"),
                 QStringList() << QStringLiteral("--output") << QStringLiteral("default")
                               << QStringLiteral("--mode")
                               << QStringLiteral("%1x%2").arg(size.width()).arg(size.height()));
    if (!xrandr.waitForFinished(5000))
        return false;
    return xrandr.exitStatus() == QProcess::NormalExit && xrandr.exitCode() == 0;
}

void ensureDeactivated(KiranScreenSaverProxy* proxy)
{
    if (!proxy->GetActive().value())
        return;

    QSignalSpy spy(proxy, &KiranScreenSaverProxy::ActiveChanged);
    proxy->SetActive(false);
    if (spy.count() == 0)
        spy.wait(3000);
    QTest::qWait(500);
}

struct CaptureState
{
    int captureCount = 0;
    bool fail = false;
    int failCaptureNumber = 0;
    QSize lastExpectedSize;
};

CaptureResult capturePattern(CaptureState& state, const ScreenInfo& screen)
{
    ++state.captureCount;
    state.lastExpectedSize = expectedPixelSize(screen);

    CaptureResult result;
    if (state.fail || state.captureCount == state.failCaptureNumber)
    {
        result.error = QStringLiteral("controlled capture failure");
        return result;
    }

    result.image = makePatternImage(state.lastExpectedSize, state.captureCount);
    if (result.image.isNull())
        result.error = QStringLiteral("failed to build controlled capture image");
    return result;
}

// Worker 线程使用的受控处理函数；所有状态都由互斥量保护，GUI 测试可观察调用参数。
class BlurController
{
public:
    QImage process(QImage image, int radius)
    {
        // 粗采样由 GUI 线程同步执行：不计入异步调用、不参与阻塞控制，失败语义与精修一致。
        const bool synchronous = QThread::currentThread() == QCoreApplication::instance()->thread();

        QMutexLocker locker(&m_mutex);
        if (synchronous)
        {
            ++m_coarseCalls;
            m_coarseSize = image.size();
            const bool coarseFail = m_fail;
            const bool stageColors = m_stageColors;
            locker.unlock();
            if (coarseFail)
                return QImage();
            return stageColors ? solidImage(image.size(), QColor(230, 20, 230))
                               : image.copy();
        }

        ++m_calls;
        m_lastRadius = radius;
        m_lastSize = image.size();
        m_condition.wakeAll();

        while (m_block && !m_release)
            m_condition.wait(&m_mutex);

        const bool fail = m_fail;
        const bool stageColors = m_stageColors;
        locker.unlock();

        if (fail)
            return QImage();
        return stageColors ? solidImage(image.size(), QColor(20, 220, 20))
                           : image;
    }

    int coarseCalls() const
    {
        QMutexLocker locker(&m_mutex);
        return m_coarseCalls;
    }

    QSize coarseSize() const
    {
        QMutexLocker locker(&m_mutex);
        return m_coarseSize;
    }

    bool waitForCalls(int expected, int timeoutMs)
    {
        QElapsedTimer timer;
        timer.start();
        QMutexLocker locker(&m_mutex);
        while (m_calls < expected && timer.elapsed() < timeoutMs)
        {
            const int remaining = qMax(1, timeoutMs - int(timer.elapsed()));
            m_condition.wait(&m_mutex, qMin(remaining, 50));
        }
        return m_calls >= expected;
    }

    void setBlock(bool block, bool release = false)
    {
        QMutexLocker locker(&m_mutex);
        m_block = block;
        m_release = release;
        if (release)
            m_condition.wakeAll();
    }

    void release()
    {
        QMutexLocker locker(&m_mutex);
        m_release = true;
        m_block = false;
        m_condition.wakeAll();
    }

    void setFail(bool fail)
    {
        QMutexLocker locker(&m_mutex);
        m_fail = fail;
    }

    void setStageColors(bool enabled)
    {
        QMutexLocker locker(&m_mutex);
        m_stageColors = enabled;
    }

    int calls() const
    {
        QMutexLocker locker(&m_mutex);
        return m_calls;
    }

    int lastRadius() const
    {
        QMutexLocker locker(&m_mutex);
        return m_lastRadius;
    }

    QSize lastSize() const
    {
        QMutexLocker locker(&m_mutex);
        return m_lastSize;
    }

private:
    static QImage solidImage(const QSize& size, const QColor& color)
    {
        QImage image(size, QImage::Format_ARGB32_Premultiplied);
        image.fill(color);
        return image;
    }

    mutable QMutex m_mutex;
    QWaitCondition m_condition;
    int m_calls = 0;
    int m_coarseCalls = 0;
    int m_lastRadius = 0;
    QSize m_lastSize;
    QSize m_coarseSize;
    bool m_block = false;
    bool m_release = false;
    bool m_fail = false;
    bool m_stageColors = false;
};

struct ScreenManagerHarness
{
    explicit ScreenManagerHarness(const std::shared_ptr<BlurController>& controller,
                                  bool validProcessor = true,
                                  FadeInterface* fadeInterface = nullptr)
        : fade(new Fade(fadeInterface)),
          captureState(new CaptureState),
          blur(controller)
    {
        processor = new BackgroundProcessor(
            validProcessor
                ? BackgroundProcessor::Limits()
                : BackgroundProcessor::Limits(0, 9000000, 8192, 100),
            [controller](const QImage& image, int radius)
            {
                return controller->process(image, radius);
            });
        const auto state = captureState;
        manager.reset(new ScreenManager(
            fade.get(),
            [state](const ScreenInfo& screen) { return capturePattern(*state, screen); },
            std::unique_ptr<BackgroundProcessor>(processor)));
    }

    ~ScreenManagerHarness()
    {
        // 断言失败时的栈回退也必须放行 Worker，避免 Processor::stop() 无限等待。
        if (blur)
            blur->setBlock(false, true);
    }

    std::unique_ptr<Fade> fade;
    std::shared_ptr<CaptureState> captureState;
    std::shared_ptr<BlurController> blur;
    BackgroundProcessor* processor = nullptr;
    std::unique_ptr<ScreenManager> manager;
};

class DesktopPattern : public QWidget
{
public:
    explicit DesktopPattern(QScreen* screen)
    {
        setWindowFlags(Qt::Window | Qt::FramelessWindowHint |
                       Qt::BypassWindowManagerHint | Qt::NoDropShadowWindowHint);
        setAttribute(Qt::WA_OpaquePaintEvent);
        setGeometry(screen->geometry());
        m_image = makePatternImage(screen->size(), 0);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.drawImage(rect(), m_image);
    }

private:
    QImage m_image;
};

class RecordingFadeInterface : public FadeInterface
{
public:
    bool setup() override
    {
        return true;
    }

    void finish() override
    {
        ++finishCount;
    }

    bool setAlphaGamma(double alpha) override
    {
        lastAlpha = alpha;
        return true;
    }

    int finishCount = 0;
    double lastAlpha = -1.0;
};

}  // namespace

QString DynamicBackgroundTest::createWallpaper(const QString& name, const QColor& color)
{
    const QString path = QDir(m_tempDir.path()).filePath(name + QLatin1String(".png"));
    QImage image(64, 64, QImage::Format_RGB32);
    image.fill(color);
    if (!image.save(path, "PNG"))
        return QString();
    return path;
}

void DynamicBackgroundTest::setDynamicSettings(bool enabled, int radius)
{
    QVERIFY2(QGSettings::isSchemaInstalled(kScreensaverSchema),
             "dynamic background test requires the real screensaver schema");

    QGSettings settings(kScreensaverSchema, "");
    settings.set(kDynamicEnabledKey, enabled);
    settings.set(kDynamicRadiusKey, radius);

    QTRY_VERIFY_WITH_TIMEOUT(
        Prefs::getInstance()->getDynamicBackgroundEnabled() == enabled, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(
        Prefs::getInstance()->getDynamicBackgroundBlurRadius() == radius, 3000);
}

void DynamicBackgroundTest::setWallpaper(const QString& path)
{
    QVERIFY2(QGSettings::isSchemaInstalled(kAppearanceSchema),
             "dynamic background test requires the appearance schema");

    QGSettings settings(kAppearanceSchema, "");
    settings.set(kLockScreenBackgroundKey, path);
    QTRY_VERIFY_WITH_TIMEOUT(
        Prefs::getInstance()->getLockScreenBackground() == path, 3000);
}

void DynamicBackgroundTest::initTestCase()
{
    QVERIFY2(m_tempDir.isValid(), "failed to create dynamic background test directory");
    QVERIFY2(QGuiApplication::primaryScreen() != nullptr, "no QScreen is available");
    QVERIFY2(QGSettings::isSchemaInstalled(kScreensaverSchema),
             "real screensaver schema is not available; fixture setup failed");
    QVERIFY2(QGSettings::isSchemaInstalled(kAppearanceSchema),
             "appearance schema is not available; fixture setup failed");
    QVERIFY2(Prefs::getInstance()->init(), "Prefs initialization failed");

    m_originalBackground = Prefs::getInstance()->getLockScreenBackground();
    m_originalDynamicEnabled = Prefs::getInstance()->getDynamicBackgroundEnabled();
    m_originalDynamicRadius = Prefs::getInstance()->getDynamicBackgroundBlurRadius();

    m_wallpaperA = createWallpaper("wallpaper-a", QColor(24, 160, 230));
    m_wallpaperB = createWallpaper("wallpaper-b", QColor(220, 40, 160));
    QVERIFY2(!m_wallpaperA.isEmpty(), "failed to create wallpaper A");
    QVERIFY2(!m_wallpaperB.isEmpty(), "failed to create wallpaper B");

    setDynamicSettings(false, 35);
    setWallpaper(m_wallpaperA);
}

void DynamicBackgroundTest::cleanupTestCase()
{
    setDynamicSettings(m_originalDynamicEnabled, m_originalDynamicRadius);
    setWallpaper(m_originalBackground);
}

void DynamicBackgroundTest::cleanup()
{
    setDynamicSettings(false, 35);
    setWallpaper(m_wallpaperA);
    QTest::qWait(100);
}

void DynamicBackgroundTest::testStaticActivationDoesNotCapture()
{
    setDynamicSettings(false, 35);
    setWallpaper(m_wallpaperA);

    ScreenManagerHarness harness(
        std::shared_ptr<BlurController>(new BlurController));

    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(findBackgroundWindow() != nullptr, 3000);
    Window* window = findBackgroundWindow();
    QVERIFY(window != nullptr);
    QCOMPARE(window->backgroundMode(), BackgroundMode::BlurTransition);

    const QColor staticColor = colorAt(renderBackground(window), 0.5, 0.5);
    QVERIFY2(staticColor.blue() > staticColor.red(),
             "static wallpaper was not rendered");

    QCOMPARE(harness.captureState->captureCount, 0);
    QTRY_COMPARE_WITH_TIMEOUT(harness.blur->coarseCalls(), 1, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(harness.blur->calls(), 1, 3000);

    QVERIFY(harness.manager->setActive(false));
    QTRY_VERIFY_WITH_TIMEOUT(findBackgroundWindow() == nullptr, 3000);

    // 连续第二次静态激活同样不得创建动态资格或启动处理任务。
    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(findBackgroundWindow() != nullptr, 3000);
    QCOMPARE(harness.captureState->captureCount, 0);
    QTRY_COMPARE_WITH_TIMEOUT(harness.blur->calls(), 2, 3000);
    QVERIFY(harness.manager->setActive(false));
}

void DynamicBackgroundTest::testStaticLockPreparesBeforeLockerIsShown()
{
    setDynamicSettings(false, 35);
    setWallpaper(m_wallpaperA);
    ScreenManagerHarness harness(std::make_shared<BlurController>());
    QVERIFY(harness.manager->init());

    QVERIFY(harness.manager->setActive(true));
    harness.manager->setScreenSaverActive(true);
    QTRY_COMPARE_WITH_TIMEOUT(harness.blur->coarseCalls(), 1, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(harness.blur->calls(), 1, 3000);

    QVERIFY(harness.manager->setLockActive(true));
    QVERIFY(!harness.manager->getLockVisible());
    QCOMPARE(queryKeyboardGrabStatus(), int(XCB_GRAB_STATUS_ALREADY_GRABBED));
    QTRY_COMPARE_WITH_TIMEOUT(harness.blur->coarseCalls(), 1, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(harness.blur->calls(), 1, 3000);

    Window* window = findBackgroundWindow();
    QVERIFY(window != nullptr);
    QCOMPARE(window->blurOpacity(), 0.0);
    harness.manager->setLockVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(window->blurOpacity() > 0.0, 3000);
    harness.manager->setLockVisible(false);
    QTRY_COMPARE_WITH_TIMEOUT(window->blurOpacity(), 0.0, 3000);
    QCOMPARE(harness.captureState->captureCount, 0);
    QCOMPARE(harness.blur->coarseCalls(), 1);
    QCOMPARE(harness.blur->calls(), 1);
    QVERIFY(harness.manager->setActive(false));
}

void DynamicBackgroundTest::testStaticCyclesPrepareEachTime()
{
    setDynamicSettings(false, 35);
    setWallpaper(m_wallpaperA);
    ScreenManagerHarness harness(std::make_shared<BlurController>());
    QVERIFY(harness.manager->init());

    for (int cycle = 0; cycle < 3; ++cycle)
    {
        QVERIFY(harness.manager->setActive(true));
        QTRY_VERIFY_WITH_TIMEOUT(findBackgroundWindow() != nullptr, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(harness.blur->coarseCalls(), cycle + 1, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(harness.blur->calls(), cycle + 1, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(harness.processor->outstandingCount(), 0, 3000);
        QCOMPARE(harness.captureState->captureCount, 0);
        QVERIFY(harness.manager->setActive(false));
        QVERIFY(findBackgroundWindow() == nullptr);
    }
}

void DynamicBackgroundTest::testFastDeactivateRestoresFade()
{
    setDynamicSettings(false, 35);
    setWallpaper(m_wallpaperA);

    auto* recording = new RecordingFadeInterface;
    ScreenManagerHarness harness(
        std::shared_ptr<BlurController>(new BlurController), true, recording);

    // 通过真实淡出流程把 alpha 降到 1.0 以下，再由快速解锁观察立即复位。
    QVERIFY(harness.fade->startAsync());
    QTRY_VERIFY_WITH_TIMEOUT(recording->lastAlpha >= 0.0 && recording->lastAlpha < 1.0, 3000);
    QVERIFY(harness.fade->getActive());

    QVERIFY(harness.manager->setActive(true));
    QVERIFY(harness.manager->setActive(false));

    QCOMPARE(recording->lastAlpha, 1.0);
    QCOMPARE(recording->finishCount, 1);
    QVERIFY(!harness.fade->getActive());
}

void DynamicBackgroundTest::testDynamicSuccessAndFallback()
{
    setDynamicSettings(true, 9);
    setWallpaper(m_wallpaperA);

    ScreenManagerHarness harness(
        std::shared_ptr<BlurController>(new BlurController));

    // 捕获失败：窗口保持静态背景，只提交静态回退处理任务。
    harness.captureState->fail = true;
    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(findBackgroundWindow() != nullptr, 3000);
    Window* window = findBackgroundWindow();
    QVERIFY(window != nullptr);
    QCOMPARE(window->backgroundMode(), BackgroundMode::BlurTransition);
    const QColor captureFailureColor = colorAt(renderBackground(window), 0.5, 0.5);
    QVERIFY2(captureFailureColor.blue() > captureFailureColor.red(),
             "capture failure did not fall back to the static wallpaper");
    QCOMPARE(harness.captureState->captureCount, 1);
    QTRY_COMPARE_WITH_TIMEOUT(harness.blur->calls(), 1, 3000);
    QVERIFY(harness.manager->setActive(false));

    // 处理失败：结果不切换固定图，只回退静态。
    harness.captureState->fail = false;
    harness.blur->setFail(true);
    QVERIFY(harness.manager->setActive(true));
    QTRY_COMPARE_WITH_TIMEOUT(harness.blur->calls(), 3, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(harness.processor->outstandingCount(), 0, 3000);
    window = findBackgroundWindow();
    QVERIFY(window != nullptr);
    QCOMPARE(window->backgroundMode(), BackgroundMode::BlurTransition);
    const QColor blurFailureColor = colorAt(renderBackground(window), 0.5, 0.5);
    QVERIFY2(blurFailureColor.blue() > blurFailureColor.red(),
             "blur failure did not fall back to the static wallpaper");
    QCOMPARE(harness.captureState->captureCount, 2);
    QVERIFY(harness.manager->setActive(false));

    // 成功：受控处理结果切换固定图，像素来自本次捕获内容。
    harness.blur->setFail(false);
    harness.blur->setBlock(true);
    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(harness.blur->waitForCalls(4, 50), 3000);
    window = findBackgroundWindow();
    QVERIFY(window != nullptr);
    QCOMPARE(window->backgroundMode(), BackgroundMode::FixedImage);
    const QColor pendingColor = colorAt(renderBackground(window), 0.5, 0.5);
    QVERIFY2(!(pendingColor.red() == 0 && pendingColor.green() == 0 && pendingColor.blue() == 0),
             "dynamic window did not show the coarse background while refining");

    // 粗采样已上屏：窗口不再停在纯黑占位，而是显示 1/16 粗模糊图
    QCOMPARE(harness.blur->coarseCalls(), 4);
    const QSize expectedCoarse = QSize(qMax(1, harness.captureState->lastExpectedSize.width() / 16),
                                       qMax(1, harness.captureState->lastExpectedSize.height() / 16));
    QCOMPARE(harness.blur->coarseSize(), expectedCoarse);

    harness.blur->release();
    QTRY_VERIFY_WITH_TIMEOUT(
        findBackgroundWindow() != nullptr &&
            findBackgroundWindow()->backgroundMode() == BackgroundMode::FixedImage,
        5000);
    window = findBackgroundWindow();
    QVERIFY(window != nullptr);
    QCOMPARE(harness.captureState->captureCount, 3);
    QCOMPARE(harness.blur->calls(), 4);
    QCOMPARE(harness.blur->lastRadius(), 2);
    QCOMPARE(harness.blur->lastSize(),
             QSize(qMax(1, harness.captureState->lastExpectedSize.width() / 4),
                   qMax(1, harness.captureState->lastExpectedSize.height() / 4)));

    const QImage fixed = renderBackground(window);
    const QColor topLeft = colorAt(fixed, 0.25, 0.25);
    const QColor bottomRight = colorAt(fixed, 0.75, 0.75);
    QVERIFY2(topLeft.red() > topLeft.green() && topLeft.red() > topLeft.blue(),
             "fixed background does not contain the captured red region");
    QVERIFY2(bottomRight.blue() < 80 && bottomRight.red() > 150,
             "fixed background does not contain the captured yellow region");

    QVERIFY(harness.manager->setActive(false));
}

void DynamicBackgroundTest::testDynamicProcessorStartFailureKeepsActivation()
{
    setDynamicSettings(true, 8);
    setWallpaper(m_wallpaperA);

    // 非法 Processor 配置使 start() 失败；动态背景降级不得令锁屏激活失败。
    ScreenManagerHarness harness(
        std::shared_ptr<BlurController>(new BlurController), false);

    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(findBackgroundWindow() != nullptr, 3000);
    Window* window = findBackgroundWindow();
    QVERIFY(window != nullptr);
    QCOMPARE(window->backgroundMode(), BackgroundMode::BlurTransition);
    QCOMPARE(harness.captureState->captureCount, 0);
    QCOMPARE(harness.blur->calls(), 0);

    const QColor staticColor = colorAt(renderBackground(window), 0.5, 0.5);
    QVERIFY2(staticColor.blue() > staticColor.red(),
             "processor startup failure did not keep the static background");
    QVERIFY(harness.manager->setActive(false));
}

void DynamicBackgroundTest::testConfigAppliesNextCycle()
{
    setDynamicSettings(true, 7);
    setWallpaper(m_wallpaperA);

    ScreenManagerHarness harness(
        std::shared_ptr<BlurController>(new BlurController));
    harness.blur->setBlock(true);

    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(harness.blur->waitForCalls(1, 50), 3000);
    QCOMPARE(harness.blur->lastRadius(), 2);
    QCOMPARE(harness.captureState->captureCount, 1);

    // 当前周期的参数在入口已快照，配置变化不重建当前捕获或处理任务。
    setDynamicSettings(false, 44);
    QTest::qWait(250);
    QCOMPARE(harness.captureState->captureCount, 1);
    QCOMPARE(harness.blur->calls(), 1);
    QCOMPARE(harness.blur->lastRadius(), 2);

    harness.blur->release();
    QTRY_VERIFY_WITH_TIMEOUT(
        findBackgroundWindow() != nullptr &&
            findBackgroundWindow()->backgroundMode() == BackgroundMode::FixedImage,
        3000);
    QVERIFY(harness.manager->setActive(false));

    // 下一次激活读取到静态模式，不捕获但会提交静态模糊任务。
    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(findBackgroundWindow() != nullptr, 3000);
    QCOMPARE(harness.captureState->captureCount, 1);
    QTRY_COMPARE_WITH_TIMEOUT(harness.blur->calls(), 2, 3000);
    QCOMPARE(harness.blur->lastRadius(), 11);
    QVERIFY(harness.manager->setActive(false));

    setDynamicSettings(true, 44);
    QVERIFY(harness.manager->setActive(true));
    QTRY_COMPARE_WITH_TIMEOUT(harness.blur->calls(), 3, 3000);
    QCOMPARE(harness.captureState->captureCount, 2);
    QCOMPARE(harness.blur->lastRadius(), 11);
    QVERIFY(harness.manager->setActive(false));
}

void DynamicBackgroundTest::testNoRecaptureOnLockerSwitch()
{
    setDynamicSettings(true, 8);
    setWallpaper(m_wallpaperA);

    ScreenManagerHarness harness(
        std::shared_ptr<BlurController>(new BlurController));

    // 该用例经正常插件入口创建认证框，插件不可用属于测试 fixture 失败。
    QVERIFY2(harness.manager->init(), "locker plugin initialization failed");
    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(
        findBackgroundWindow() != nullptr &&
            findBackgroundWindow()->backgroundMode() == BackgroundMode::FixedImage,
        5000);
    // 粗图立即上屏、精修随后替换：等异步任务清空后再取基准，避免截到粗图
    QTRY_COMPARE_WITH_TIMEOUT(harness.processor->outstandingCount(), 0, 5000);
    QTest::qWait(100);

    Window* window = findBackgroundWindow();
    QVERIFY(window != nullptr);
    const QImage fixedBefore = renderBackground(window);
    QCOMPARE(harness.captureState->captureCount, 1);

    QVERIFY(harness.manager->setLockActive(true));
    harness.manager->setLockVisible(true);
    QVERIFY(harness.manager->getLockVisible());
    QTRY_VERIFY_WITH_TIMEOUT(findLockerWidget() != nullptr, 3000);
    QTest::qWait(200);
    QCOMPARE(harness.captureState->captureCount, 1);
    QCOMPARE(harness.blur->calls(), 1);

    harness.manager->setLockVisible(false);
    QVERIFY(!harness.manager->getLockVisible());
    harness.manager->setScreenSaverActive(true);
    harness.manager->setScreenSaverActive(false);
    QTest::qWait(200);

    window = findBackgroundWindow();
    QVERIFY(window != nullptr);
    QCOMPARE(window->backgroundMode(), BackgroundMode::FixedImage);
    QVERIFY2(renderBackground(window) == fixedBefore,
             "locker/screensaver switching changed the fixed background");
    QCOMPARE(harness.captureState->captureCount, 1);

    // 重复激活按既有语义返回 false，且不得触发新捕获。
    QVERIFY(!harness.manager->setActive(true));
    QCOMPARE(harness.captureState->captureCount, 1);

    QVERIFY(harness.manager->setLockActive(false));
    QVERIFY(harness.manager->setActive(false));
}

void DynamicBackgroundTest::testWallpaperChangeDoesNotReplaceFixedImage()
{
    setDynamicSettings(true, 8);
    setWallpaper(m_wallpaperA);

    ScreenManagerHarness harness(
        std::shared_ptr<BlurController>(new BlurController));
    QVERIFY2(harness.manager->init(), "locker plugin initialization failed");

    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(
        findBackgroundWindow() != nullptr &&
            findBackgroundWindow()->backgroundMode() == BackgroundMode::FixedImage,
        5000);
    QTRY_COMPARE_WITH_TIMEOUT(harness.processor->outstandingCount(), 0, 5000);
    QTest::qWait(100);
    Window* window = findBackgroundWindow();
    QVERIFY(window != nullptr);
    const QImage fixedBefore = renderBackground(window);

    setWallpaper(m_wallpaperB);
    QTest::qWait(300);
    QVERIFY2(renderBackground(window) == fixedBefore,
             "wallpaper change replaced a successful fixed image");
    QVERIFY(harness.manager->setActive(false));

    // 失败/等待静态的屏幕读取最新壁纸。
    harness.captureState->fail = true;
    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(findBackgroundWindow() != nullptr, 3000);
    window = findBackgroundWindow();
    QVERIFY(window != nullptr);
    const QColor latestStatic = colorAt(renderBackground(window), 0.5, 0.5);
    QVERIFY2(latestStatic.red() > 150 && latestStatic.blue() > 80,
             "static fallback did not use the latest wallpaper");
    QVERIFY(harness.manager->setActive(false));

    // 动态成功后的失效回退同样使用最新壁纸。
    harness.captureState->fail = false;
    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(
        findBackgroundWindow() != nullptr &&
            findBackgroundWindow()->backgroundMode() == BackgroundMode::FixedImage,
        5000);
    QScreen* screen = QGuiApplication::primaryScreen();
    QVERIFY(harness.manager->setLockActive(true));
    harness.manager->setLockVisible(true);
    QVERIFY(QMetaObject::invokeMethod(harness.manager.get(), "handleScreenRemoved",
                                      Qt::DirectConnection, Q_ARG(QScreen*, screen)));
    QVERIFY(QMetaObject::invokeMethod(harness.manager.get(), "handleScreenAdded",
                                      Qt::DirectConnection, Q_ARG(QScreen*, screen)));

    window = findBackgroundWindow();
    QVERIFY(window != nullptr);
    QCOMPARE(window->backgroundMode(), BackgroundMode::BlurTransition);
    const QColor fallbackColor = colorAt(renderBackground(window), 0.5, 0.5);
    QVERIFY2(fallbackColor.red() > 150 && fallbackColor.blue() > 80,
             "invalidated dynamic screen did not fall back to the latest wallpaper");
    QTRY_VERIFY_WITH_TIMEOUT(window->getBlurBackground() && window->blurOpacity() > 0, 3000);
    QCOMPARE(harness.captureState->captureCount, 3);

    QVERIFY(harness.manager->setLockActive(false));
    QVERIFY(harness.manager->setActive(false));
}

void DynamicBackgroundTest::testStaleResultAfterDeactivate()
{
    setDynamicSettings(true, 8);
    setWallpaper(m_wallpaperA);

    ScreenManagerHarness harness(
        std::shared_ptr<BlurController>(new BlurController));
    harness.blur->setBlock(true);

    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(harness.blur->waitForCalls(1, 50), 3000);
    QCOMPARE(harness.captureState->captureCount, 1);

    QElapsedTimer unlockTimer;
    unlockTimer.start();
    QVERIFY(harness.manager->setActive(false));
    QVERIFY2(unlockTimer.elapsed() < 1000,
             "deactivate waited for the running blur task");

    // 新周期提交时旧任务仍阻塞；先确认新窗口存在，再释放旧结果。
    harness.blur->setBlock(false);
    QVERIFY(harness.manager->setActive(true));
    QCOMPARE(harness.captureState->captureCount, 2);
    Window* window = findBackgroundWindow();
    QVERIFY(window != nullptr);

    harness.blur->release();
    QTRY_COMPARE_WITH_TIMEOUT(harness.processor->outstandingCount(), 0, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(
        findBackgroundWindow() != nullptr &&
            findBackgroundWindow()->backgroundMode() == BackgroundMode::FixedImage,
        5000);

    window = findBackgroundWindow();
    QVERIFY(window != nullptr);
    const QColor marker = colorAt(renderBackground(window), 0.5, 0.5);
    QVERIFY2(marker.green() > 150 && marker.blue() > 150 && marker.red() < 80,
             "stale image from the previous cycle was applied to the new window");

    QVERIFY(harness.manager->setActive(false));
}

void DynamicBackgroundTest::testScreenInvalidation()
{
    setDynamicSettings(true, 8);
    setWallpaper(m_wallpaperA);
    QScreen* screen = QGuiApplication::primaryScreen();

    ScreenManagerHarness harness(
        std::shared_ptr<BlurController>(new BlurController));

    // 阶段 1：旧周期任务运行中，新周期任务排队；属性未变时属性信号必须完全 no-op。
    harness.blur->setBlock(true);
    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(harness.blur->waitForCalls(1, 50), 3000);
    QVERIFY(harness.manager->setActive(false));

    QVERIFY(harness.manager->setActive(true));
    QCOMPARE(harness.captureState->captureCount, 2);
    QTRY_COMPARE_WITH_TIMEOUT(harness.processor->outstandingCount(), 2, 3000);

    Window* window = findBackgroundWindow();
    QVERIFY(window != nullptr);
    QVERIFY(QMetaObject::invokeMethod(harness.manager.get(), "handleScreenPropertiesChanged",
                                      Qt::DirectConnection, Q_ARG(QScreen*, screen)));
    QTest::qWait(100);
    QCOMPARE(harness.captureState->captureCount, 2);
    QCOMPARE(harness.processor->outstandingCount(), 2);
    QCOMPARE(findBackgroundWindow(), window);
    // 粗采样在截图后同步上屏，因此等待精修期间窗口已是固定图
    QCOMPARE(window->backgroundMode(), BackgroundMode::FixedImage);

    // 放行后排队任务仍完成交付，证明属性 no-op 没有取消任务或丢弃结果。
    harness.blur->release();
    QTRY_VERIFY_WITH_TIMEOUT(
        findBackgroundWindow() != nullptr &&
            findBackgroundWindow()->backgroundMode() == BackgroundMode::FixedImage,
        5000);
    QTRY_COMPARE_WITH_TIMEOUT(harness.processor->outstandingCount(), 0, 3000);
    QCOMPARE(harness.captureState->captureCount, 2);

    // 固定图已应用后，属性未变同样不得换背景或重新捕获。
    window = findBackgroundWindow();
    QVERIFY(window != nullptr);
    const QImage fixedBefore = renderBackground(window);
    QVERIFY(QMetaObject::invokeMethod(harness.manager.get(), "handleScreenPropertiesChanged",
                                      Qt::DirectConnection, Q_ARG(QScreen*, screen)));
    QTest::qWait(100);
    QCOMPARE(harness.captureState->captureCount, 2);
    QCOMPARE(window->backgroundMode(), BackgroundMode::FixedImage);
    QVERIFY(renderBackground(window) == fixedBefore);
    QVERIFY(harness.manager->setActive(false));
}

void DynamicBackgroundTest::testHotplugWhileActive()
{
    setDynamicSettings(true, 8);
    setWallpaper(m_wallpaperA);
    QScreen* screen = QGuiApplication::primaryScreen();

    ScreenManagerHarness harness(
        std::shared_ptr<BlurController>(new BlurController));
    harness.blur->setBlock(true);

    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(harness.blur->waitForCalls(1, 50), 3000);

    // 受控模拟活动周期内移除/重接同一 QScreen；真实多输出热插拔仍由发布门槛覆盖。
    QVERIFY(QMetaObject::invokeMethod(harness.manager.get(), "handleScreenRemoved",
                                      Qt::DirectConnection, Q_ARG(QScreen*, screen)));
    QTRY_VERIFY_WITH_TIMEOUT(findBackgroundWindow() == nullptr, 3000);
    QCOMPARE(harness.processor->outstandingCount(), 1);

    harness.blur->release();
    QTRY_COMPARE_WITH_TIMEOUT(harness.processor->outstandingCount(), 0, 3000);
    QVERIFY2(findBackgroundWindow() == nullptr,
             "late result mapped a removed screen back to a window");

    QVERIFY(QMetaObject::invokeMethod(harness.manager.get(), "handleScreenAdded",
                                      Qt::DirectConnection, Q_ARG(QScreen*, screen)));
    QTRY_VERIFY_WITH_TIMEOUT(findBackgroundWindow() != nullptr, 3000);
    Window* reattached = findBackgroundWindow();
    QVERIFY(reattached != nullptr);
    QCOMPARE(reattached->backgroundMode(), BackgroundMode::BlurTransition);
    QCOMPARE(harness.captureState->captureCount, 1);
    QVERIFY(harness.manager->setActive(false));

    // 真正的新周期才可重新注册并捕获；重接阶段只保持静态覆盖。
    harness.blur->setBlock(false, true);
    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(
        findBackgroundWindow() != nullptr &&
            findBackgroundWindow()->backgroundMode() == BackgroundMode::FixedImage,
        5000);
    QCOMPARE(harness.captureState->captureCount, 2);
    QVERIFY(harness.manager->setActive(false));
}

void DynamicBackgroundTest::testMultiScreenDynamicEligibility()
{
    // 本用例由双 X screen 的 Xvfb 实例单独执行，缺少第二块 QScreen 属于 fixture 失败。
    if (qgetenv("KIRAN_TEST_USE_EXISTING_DISPLAY") != QByteArray("1"))
        QSKIP("requires two screens");
    QCOMPARE(QGuiApplication::screens().size(), 2);
    setDynamicSettings(true, 8);
    setWallpaper(m_wallpaperA);

    ScreenManagerHarness harness(
        std::shared_ptr<BlurController>(new BlurController));
    QVERIFY2(harness.manager->init(), "locker plugin initialization failed");

    // 第一块屏捕获/处理成功，第二块屏捕获失败；只影响对应屏。
    harness.captureState->failCaptureNumber = 2;
    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(findBackgroundWindows().size() == 2, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(harness.blur->calls() == 2, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(harness.processor->outstandingCount(), 0, 3000);

    int fixedCount = 0;
    int staticCount = 0;
    QImage fixedImage;
    QImage staticImage;
    const QList<Window*> windows = findBackgroundWindows();
    for (Window* window : windows)
    {
        if (window->backgroundMode() == BackgroundMode::FixedImage)
        {
            ++fixedCount;
            fixedImage = renderBackground(window);
        }
        else
        {
            ++staticCount;
            staticImage = renderBackground(window);
        }
    }

    QCOMPARE(harness.captureState->captureCount, 2);
    QCOMPARE(fixedCount, 1);
    QCOMPARE(staticCount, 1);

    const QColor fixedColor = colorAt(fixedImage, 0.25, 0.25);
    QVERIFY2(fixedColor.red() > fixedColor.green() && fixedColor.red() > fixedColor.blue(),
             "successful screen did not render the captured dynamic image");
    const QColor staticColor = colorAt(staticImage, 0.5, 0.5);
    QVERIFY2(staticColor.blue() > staticColor.red(),
             "failed screen did not remain on the static wallpaper");

    QVERIFY(harness.manager->setActive(false));

    // 第二周期两屏均成功，认证框跨屏迁移不得重新捕获或替换固定图。
    harness.captureState->failCaptureNumber = 0;
    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(
        [&harness]()
        {
            int fixed = 0;
            for (Window* window : findBackgroundWindows())
            {
                if (window->backgroundMode() == BackgroundMode::FixedImage)
                    ++fixed;
            }
            return fixed == 2 && harness.blur->calls() == 4;
        }(),
        5000);
    QCOMPARE(harness.captureState->captureCount, 4);

    const QList<Window*> fixedWindows = findBackgroundWindows();
    QCOMPARE(fixedWindows.size(), 2);
    QImage firstFixed = renderBackground(fixedWindows.at(0));
    QImage secondFixed = renderBackground(fixedWindows.at(1));

    QVERIFY(harness.manager->setLockActive(true));
    harness.manager->setLockVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(findLockerWidget() != nullptr, 3000);

    // 先确认认证框挂在起始屏，再迁移到另一屏，验证父窗口和可见性实际变化。
    QWidget* locker = findLockerWidget();
    QVERIFY(locker != nullptr);
    QWidget* initialParent = locker->parentWidget();
    QVERIFY(initialParent != nullptr);
    QVERIFY(fixedWindows.contains(qobject_cast<Window*>(initialParent)));
    QVERIFY2(waitForLockerShown(true), "locker was not shown before screen migration");

    Window* targetWindow = nullptr;
    for (Window* candidate : fixedWindows)
    {
        if (candidate != initialParent)
        {
            targetWindow = candidate;
            break;
        }
    }
    QVERIFY(targetWindow != nullptr);

    QEvent enterEvent(QEvent::Enter);
    QApplication::sendEvent(targetWindow, &enterEvent);
    QTest::qWait(200);

    QTRY_VERIFY_WITH_TIMEOUT(locker->parentWidget() == targetWindow, 3000);
    QVERIFY2(waitForLockerShown(true), "locker was not shown after screen migration");
    QCOMPARE(harness.captureState->captureCount, 4);
    QCOMPARE(harness.blur->calls(), 4);
    QVERIFY(renderBackground(fixedWindows.at(0)) == firstFixed);
    QVERIFY(renderBackground(fixedWindows.at(1)) == secondFixed);

    QVERIFY(harness.manager->setLockActive(false));
    QVERIFY(harness.manager->setActive(false));
}

void DynamicBackgroundTest::testDynamicBackgroundActivation()
{
    setDynamicSettings(true, 4);
    const QString dynamicWallpaper = createWallpaper("wallpaper-yellow", QColor(240, 220, 20));
    QVERIFY(!dynamicWallpaper.isEmpty());
    setWallpaper(dynamicWallpaper);

    QScreen* screen = QGuiApplication::primaryScreen();
    QVERIFY(screen != nullptr);
    DesktopPattern desktop(screen);
    desktop.show();
    desktop.raise();
    QTRY_VERIFY_WITH_TIMEOUT(desktop.isVisible(), 3000);
    QTest::qWait(200);

    // 确认受控 Xephyr 根窗口实际暴露测试内容，避免锁屏后把静态黑底误判为捕获成功。
    QImage rootImage = screen->grabWindow(0).toImage();
    QVERIFY(!rootImage.isNull());
    rootImage = rootImage.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    const QColor desktopTop = colorAt(rootImage, 0.25, 0.25);
    QVERIFY2(desktopTop.red() > desktopTop.green() &&
                 desktopTop.red() > desktopTop.blue(),
             "controlled desktop capture source did not show the expected test image");

    QDBusConnection bus = QDBusConnection::sessionBus();
    {
        std::unique_ptr<Manager> manager(new Manager);
        QVERIFY2(manager->init(), "real Manager initialization failed");

        KiranScreenSaverProxy proxy("com.kylinsec.Kiran.ScreenSaver",
                                    "/com/kylinsec/Kiran/ScreenSaver",
                                    bus, nullptr);
        QVERIFY2(proxy.isValid(), "real screensaver D-Bus proxy is invalid");

        QSignalSpy activeSpy(&proxy, &KiranScreenSaverProxy::ActiveChanged);
        proxy.Lock();
        QVERIFY2(activeSpy.wait(3000), "Lock did not emit ActiveChanged");
        QVERIFY2(waitForDbusProcessed(&proxy), "Lock request was not processed");
        QVERIFY2(proxy.GetActive().value(), "desktop Lock did not activate the screen manager");

        QTRY_VERIFY_WITH_TIMEOUT(findBackgroundWindow() != nullptr, 8000);
        Window* window = findBackgroundWindow();
        QVERIFY(window != nullptr);

        // 高频棋盘只有精修图能保留强边缘；粗图放大后边缘平滑，以此等待真实精图上屏。
        const QRect probe = checkerProbeRect(window->size());
        QVERIFY(probe.isValid());
        QElapsedTimer fineTimer;
        fineTimer.start();
        int darkPixels = 0;
        int brightPixels = 0;
        int strongEdges = 0;
        while (fineTimer.elapsed() < 8000)
        {
            const CheckerContrast contrast = checkerContrast(renderBackground(window), probe);
            darkPixels = contrast.dark;
            brightPixels = contrast.bright;
            strongEdges = contrast.strongEdges;
            // 粗图 1/16 最近邻放大后棋盘平滑，强边缘为 0；精图仍保留清晰边缘。
            if (darkPixels >= 500 && brightPixels >= 500 && strongEdges >= 200)
                break;
            QTest::qWait(20);
        }
        QVERIFY2(darkPixels >= 500 && brightPixels >= 500 && strongEdges >= 200,
                 qPrintable(QString("dynamic fine background did not reach the window: "
                                    "dark=%1 bright=%2 edges=%3 probe=%4x%5")
                                .arg(darkPixels)
                                .arg(brightPixels)
                                .arg(strongEdges)
                                .arg(probe.width())
                                .arg(probe.height())));

        const QImage fixed = renderBackground(window);
        const QColor top = colorAt(fixed, 0.25, 0.25);
        const QColor bottom = colorAt(fixed, 0.25, 0.75);
        QVERIFY2(top.red() > top.green() && top.red() > top.blue(),
                 qPrintable(QString("real dynamic background did not preserve captured top content: "
                                    "top=%1,%2,%3 bottom=%4,%5,%6")
                                .arg(top.red())
                                .arg(top.green())
                                .arg(top.blue())
                                .arg(bottom.red())
                                .arg(bottom.green())
                                .arg(bottom.blue())));
        QVERIFY2(bottom.blue() > bottom.red(),
                 qPrintable(QString("real dynamic background did not preserve captured bottom content: "
                                    "top=%1,%2,%3 bottom=%4,%5,%6")
                                .arg(top.red())
                                .arg(top.green())
                                .arg(top.blue())
                                .arg(bottom.red())
                                .arg(bottom.green())
                                .arg(bottom.blue())));

        QWidget* locker = findLockerWidget();
        QVERIFY2(locker != nullptr, "locker widget was not created");
        QVERIFY2(waitForLockerShown(true), "locker widget was not shown");
        QVERIFY2(queryKeyboardGrabStatus() == XCB_GRAB_STATUS_ALREADY_GRABBED,
                 "keyboard was not grabbed after real Lock");

        QTest::keyClick(window, Qt::Key_A);
        QTest::qWait(300);
        QVERIFY2(proxy.GetActive().value(), "auth UI became dismissible by a plain key press");

        // 锁屏窗口以全屏覆盖接收指针事件，不单独 Grab 指针；点击同样不得绕过锁定。
        QTest::mouseClick(window, Qt::LeftButton);
        QTest::qWait(300);
        QVERIFY2(proxy.GetActive().value(), "auth UI became dismissible by a plain pointer click");

        ensureDeactivated(&proxy);
        QTRY_COMPARE_WITH_TIMEOUT(queryKeyboardGrabStatus(), int(XCB_GRAB_STATUS_SUCCESS), 3000);
    }
    bus.unregisterObject("/com/kylinsec/Kiran/ScreenSaver");
    bus.unregisterObject("/org/mate/ScreenSaver");
    bus.unregisterService("com.kylinsec.Kiran.ScreenSaver");
    bus.unregisterService("org.mate.ScreenSaver");
}

void DynamicBackgroundTest::testCoverageLifecycle()
{
    setDynamicSettings(false, 35);
    setWallpaper(m_wallpaperA);

    QScreen* screen = QGuiApplication::primaryScreen();
    QVERIFY(screen != nullptr);

    DesktopPattern desktop(screen);
    desktop.show();
    desktop.raise();
    QTRY_VERIFY_WITH_TIMEOUT(desktop.isVisible(), 3000);
    QTest::qWait(100);

    const QColor desktopColor = rootWindowColor(screen, 0.25, 0.25);
    QVERIFY2(desktopColor.isValid(), "root window sample is unavailable");
    QVERIFY2(desktopColor.red() > desktopColor.blue(),
             "desktop pattern is not visible before activation");

    auto staticController = std::make_shared<BlurController>();
    staticController->setStageColors(true);
    staticController->setBlock(true);
    ScreenManagerHarness harness(staticController);
    QVERIFY(harness.manager->init());

    QVERIFY(harness.manager->setActive(true));
    QVERIFY2(waitForRootColorChange(screen, 0.25, 0.25, desktopColor, 24, 3000),
             "cover window did not replace the desktop pixels");

    harness.manager->setScreenSaverActive(true);
    QVERIFY(harness.manager->setLockActive(true));
    QCOMPARE(queryKeyboardGrabStatus(), int(XCB_GRAB_STATUS_ALREADY_GRABBED));
    QTRY_VERIFY_WITH_TIMEOUT(staticController->calls() >= 1, 3000);

    harness.manager->setLockVisible(true);
    QVERIFY2(waitForLockerShown(true), "locker widget did not become visible");

    QVERIFY2(waitForRootColorNear(screen, 0.25, 0.25, QColor(230, 20, 230), 60,
                                  3000),
             "static coarse blur layer did not become visible");
    staticController->release();
    QVERIFY2(waitForRootColorNear(screen, 0.25, 0.25, QColor(20, 220, 20), 60,
                                  3000),
             "static fine blur layer did not become visible");

    QVERIFY(QMetaObject::invokeMethod(harness.manager.get(), "handleScreenRemoved",
                                      Qt::DirectConnection, Q_ARG(QScreen*, screen)));
    QTRY_VERIFY_WITH_TIMEOUT(findBackgroundWindow() == nullptr, 3000);
    QVERIFY2(waitForRootColorNear(screen, 0.25, 0.25, desktopColor, 24, 3000),
             "desktop pixels did not return after screen removal");

    QVERIFY(QMetaObject::invokeMethod(harness.manager.get(), "handleScreenAdded",
                                      Qt::DirectConnection, Q_ARG(QScreen*, screen)));
    QVERIFY2(waitForRootColorChange(screen, 0.25, 0.25, desktopColor, 24,
                                    3000),
             "hotplugged screen did not become covered");

    QVERIFY(harness.manager->setActive(false));

    setDynamicSettings(true, 8);
    auto dynamicController = std::make_shared<BlurController>();
    dynamicController->setStageColors(true);
    dynamicController->setBlock(true);
    ScreenManagerHarness dynamicHarness(dynamicController);
    QVERIFY(dynamicHarness.manager->init());
    QTest::qWait(50);

    QVERIFY(dynamicHarness.manager->setActive(true));
    QVERIFY2(waitForRootColorNear(screen, 0.25, 0.25, QColor(230, 20, 230), 60,
                                  3000),
             "dynamic coarse background did not become visible");
    QTRY_VERIFY_WITH_TIMEOUT(dynamicController->calls() >= 1, 3000);
    dynamicController->release();
    QVERIFY2(waitForRootColorNear(screen, 0.25, 0.25, QColor(20, 220, 20), 60,
                                  3000),
             "dynamic fine background did not become visible");
    QVERIFY(dynamicHarness.manager->setActive(false));
}

void DynamicBackgroundTest::testDisplayModeChange()
{
    if (qgetenv("KIRAN_TEST_ALLOW_MODE_CHANGE") != QByteArray("1"))
        QSKIP("requires an isolated display that supports RandR mode changes");

    QScreen* screen = QGuiApplication::primaryScreen();
    QVERIFY(screen != nullptr);
    const QSize originalSize = screen->size();
    QVERIFY(!originalSize.isEmpty());
    QCOMPARE(originalSize, QSize(1024, 768));

    // 无论断言在哪一步返回，都把显示模式恢复到进入用例时的尺寸。
    struct DisplayModeRestore
    {
        QSize size;
        ~DisplayModeRestore()
        {
            if (!size.isEmpty())
                setDisplayMode(size);
        }
    } restore{originalSize};

    setDynamicSettings(true, 8);
    setWallpaper(m_wallpaperA);

    auto controller = std::make_shared<BlurController>();
    controller->setBlock(true);
    ScreenManagerHarness harness(controller);
    QVERIFY2(harness.manager->init(), "locker plugin initialization failed");
    QVERIFY(harness.manager->setActive(true));
    QTRY_VERIFY_WITH_TIMEOUT(findBackgroundWindow() != nullptr, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(controller->calls() >= 1, 3000);

    Window* window = findBackgroundWindow();
    QVERIFY(window != nullptr);
    QCOMPARE(window->size(), originalSize);
    QCOMPARE(harness.captureState->captureCount, 1);

    const QSize newSize = originalSize == QSize(800, 600) ? QSize(1024, 768)
                                                          : QSize(800, 600);
    QVERIFY2(setDisplayMode(newSize),
             qPrintable(QString("failed to switch display mode to %1x%2")
                            .arg(newSize.width())
                            .arg(newSize.height())));

    // 真实 RandR 变化必须经 Qt 信号驱动覆盖窗尺寸更新，并触发静态回退。
    QTRY_VERIFY_WITH_TIMEOUT(screen->size() == newSize, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(window->size() == newSize, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(window->backgroundMode(), BackgroundMode::BlurTransition, 5000);
    QCOMPARE(harness.captureState->captureCount, 1);

    // 放行旧动态精图；迟到结果不得覆盖静态回退。
    controller->release();
    QTRY_COMPARE_WITH_TIMEOUT(harness.processor->outstandingCount(), 0, 5000);
    QTest::qWait(100);
    QCOMPARE(window->backgroundMode(), BackgroundMode::BlurTransition);

    const QColor fallback = colorAt(renderBackground(window), 0.5, 0.5);
    QVERIFY2(fallback.blue() > fallback.red(),
             qPrintable(QString("display change did not fall back to the static wallpaper: "
                                "%1,%2,%3")
                            .arg(fallback.red())
                            .arg(fallback.green())
                            .arg(fallback.blue())));

    QVERIFY(harness.manager->setActive(false));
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
                                     "*.critical=false");

    TestUtils::initMemoryGSettings();
    const bool useExistingDisplay =
        qgetenv("KIRAN_TEST_USE_EXISTING_DISPLAY") == QByteArray("1");
    if (!useExistingDisplay && !XephyrProcess::initXephyr())
    {
        qCritical() << "Failed to init Xephyr";
        return EXIT_FAILURE;
    }

    if (!DBusSession::initDBusSession())
    {
        qCritical() << "Failed to create D-Bus session";
        return EXIT_FAILURE;
    }

    QApplication app(argc, argv);
    Kiran::ScreenSaver::DynamicBackgroundTest test;
    return QTest::qExec(&test, argc, argv);
}
