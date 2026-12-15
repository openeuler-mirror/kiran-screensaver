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

#include "background-coordinator.h"
#include "background-processor.h"
#include "prefs.h"

#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QGSettings>
#include <QHash>
#include <QImage>
#include <QSemaphore>
#include <QSet>
#include <QSignalSpy>
#include <QSize>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <functional>
#include <utility>

using namespace Kiran::ScreenSaver;

namespace
{
const char kScreensaverSchema[] = "com.kylinsec.kiran.screensaver";
const char kAppearanceSchema[] = "com.kylinsec.kiran.appearance";
const char kDynamicEnabledKey[] = "dynamic-background-enabled";
const char kDynamicRadiusKey[] = "dynamic-background-blur-radius";
const char kDynamicDownsampleKey[] = "dynamic-background-downsample-factor";
const char kLockScreenBackgroundKey[] = "lock-screen-background";

ScreenInfo makeScreen(ScreenToken token, const QRect& geometry, qreal dpr = 1.0)
{
    ScreenInfo info;
    info.token = token;
    info.screen = nullptr;
    info.geometry = geometry;
    info.devicePixelRatio = dpr;
    return info;
}

QString writeWallpaper(QTemporaryDir& dir, const QImage& image, const QString& name)
{
    const QString path = QDir(dir.path()).filePath(name);
    return image.save(path) ? path : QString();
}

QImage solidImage(const QSize& size, const QColor& color)
{
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(color);
    image.setDevicePixelRatio(1.0);
    return image;
}

bool waitForPrefs(bool dynamicEnabled, int radius, int downsampleFactor,
                  const QString& wallpaper)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 3000)
    {
        Prefs* prefs = Prefs::getInstance();
        if (prefs->getDynamicBackgroundEnabled() == dynamicEnabled &&
            prefs->getDynamicBackgroundBlurRadius() == radius &&
            prefs->getDynamicBackgroundDownsampleFactor() == downsampleFactor &&
            (wallpaper.isEmpty() || prefs->getLockScreenBackground() == wallpaper))
            return true;
        QTest::qWait(5);
    }
    return false;
}

bool setPrefs(bool dynamicEnabled, int radius, int downsampleFactor,
              const QString& wallpaper)
{
    QGSettings settings(kScreensaverSchema, "");
    settings.set(kDynamicEnabledKey, dynamicEnabled);
    settings.set(kDynamicRadiusKey, radius);
    settings.set(kDynamicDownsampleKey, downsampleFactor);
    if (!wallpaper.isEmpty())
    {
        QGSettings appearance(kAppearanceSchema, "");
        appearance.set(kLockScreenBackgroundKey, wallpaper);
    }
    return waitForPrefs(dynamicEnabled, radius, downsampleFactor, wallpaper);
}

class FakeCapture
{
public:
    explicit FakeCapture(QStringList* events) : m_events(events) {}

    CaptureResult operator()(const ScreenInfo& screen)
    {
        m_events->append(QStringLiteral("capture:%1").arg(screen.token));
        ++m_callCount;
        m_tokens.append(screen.token);

        if (m_onCapture)
            m_onCapture();

        CaptureResult result;
        if (m_failTokens.contains(screen.token))
        {
            result.error = QStringLiteral("fake capture failure for token %1").arg(screen.token);
            return result;
        }

        const QSize expected = expectedPixelSize(screen);
        if (!expected.isValid())
        {
            result.error = QStringLiteral("fake capture could not resolve expected pixel size");
            return result;
        }

        const QSize actual = m_wrongSizeTokens.contains(screen.token)
                                 ? expected + QSize(3, 0)
                                 : expected;
        QImage image(actual, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(40 + static_cast<int>(screen.token % 180), 90, 150));
        m_images.insert(screen.token, image);
        result.image = image;
        return result;
    }

    void failFor(ScreenToken token) { m_failTokens.insert(token); }
    void wrongSizeFor(ScreenToken token) { m_wrongSizeTokens.insert(token); }
    void setOnCapture(std::function<void()> callback) { m_onCapture = std::move(callback); }

    int callCount() const { return m_callCount; }
    int callCount(ScreenToken token) const { return m_tokens.count(token); }

private:
    QStringList* m_events;
    int m_callCount = 0;
    QList<ScreenToken> m_tokens;
    QHash<ScreenToken, QImage> m_images;
    QSet<ScreenToken> m_failTokens;
    QSet<ScreenToken> m_wrongSizeTokens;
    std::function<void()> m_onCapture;
};

QImage copyBlur(const QImage& source, int)
{
    return source.copy();
}

QImage failFineBlur(const QImage& source, int)
{
    return QThread::currentThread() == QCoreApplication::instance()->thread()
               ? source.copy()
               : QImage();
}

QImage failCoarseBlur(const QImage& source, int)
{
    return QThread::currentThread() == QCoreApplication::instance()->thread()
               ? QImage()
               : source.copy();
}

QImage failAllBlur(const QImage&, int)
{
    return QImage();
}

struct BlurGate
{
    QSemaphore started;
    QSemaphore release;

    QImage operator()(const QImage& source, int)
    {
        if (QThread::currentThread() == QCoreApplication::instance()->thread())
            return source.copy();

        started.release();
        release.acquire();
        return source.copy();
    }
};

// 断言提前返回时也必须放行 Worker，避免 Processor 析构等待线程导致 CTest 挂死。
struct GateRelease
{
    explicit GateRelease(QSemaphore& semaphore) : release(semaphore) {}
    ~GateRelease() { release.release(1); }

    QSemaphore& release;
};

struct CoordinatorHarness
{
    explicit CoordinatorHarness(QStringList* events,
                                BackgroundProcessor::BlurFunction blur = copyBlur,
                                const BackgroundProcessor::Limits& limits = BackgroundProcessor::Limits())
        : capture(events),
          processor(new BackgroundProcessor(limits, std::move(blur))),
          coordinator(Prefs::getInstance(),
                      std::ref(capture),
                      std::unique_ptr<BackgroundProcessor>(processor))
    {
    }

    FakeCapture capture;
    BackgroundProcessor* const processor;
    BackgroundCoordinator coordinator;
};
}  // namespace

class TestBackgroundCoordinator : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();
    void cleanup();

    void testStaticPrepareReturnsCoarseAndRefines();
    void testDynamicPrepareUsesCoarseAndRefines();
    void testDynamicPrecheckRejectsWithoutCapture();
    void testCaptureFailureFallsBackToStatic();
    void testDynamicCoarseFailureKeepsBlackUntilFine();
    void testDynamicFineFailureRetainsCoarse();
    void testDynamicCoarseAndFineFailureFallsBackToStatic();
    void testStaticFineFailureKeepsClearWallpaper();
    void testFineSubmitRejectedKeepsCoarse();
    void testStaticLargeTargetAllowsCoarse();
    void testProcessorStartFailureKeepsActivation();
    void testLateResultAfterClearIgnored();
    void testPrepareStaticBackgroundUsesCycleSnapshot();
    void testForgetScreenIgnoresRunningResult();
    void testPrepareStaticBackgroundReplacesPendingRequest();

private:
    QTemporaryDir m_tempDir;
    QString m_wallpaperA;
    QString m_wallpaperB;
    QString m_wallpaperC;
};

void TestBackgroundCoordinator::initTestCase()
{
    qRegisterMetaType<ScreenToken>("ScreenToken");
    qRegisterMetaType<BlurResult>();
    qRegisterMetaType<BackgroundData>();
    qRegisterMetaType<BackgroundData>("BackgroundData");
    QVERIFY2(QGSettings::isSchemaInstalled(kScreensaverSchema), "screensaver schema missing");
    QVERIFY2(QGSettings::isSchemaInstalled(kAppearanceSchema), "appearance schema missing");
    QVERIFY(m_tempDir.isValid());
    QVERIFY(Prefs::getInstance()->init());

    m_wallpaperA = writeWallpaper(m_tempDir, solidImage(QSize(320, 180), QColor(24, 160, 230)),
                                  QStringLiteral("wallpaper-a.png"));
    m_wallpaperB = writeWallpaper(m_tempDir, solidImage(QSize(320, 180), QColor(220, 40, 160)),
                                  QStringLiteral("wallpaper-b.png"));
    m_wallpaperC = writeWallpaper(m_tempDir, solidImage(QSize(320, 180), QColor(20, 220, 20)),
                                  QStringLiteral("wallpaper-c.png"));
    QVERIFY(!m_wallpaperA.isEmpty());
    QVERIFY(!m_wallpaperB.isEmpty());
    QVERIFY(!m_wallpaperC.isEmpty());
    QVERIFY(setPrefs(false, 8, 4, m_wallpaperA));
}

void TestBackgroundCoordinator::cleanup()
{
    QVERIFY(setPrefs(false, 8, 4, m_wallpaperA));
}

void TestBackgroundCoordinator::testStaticPrepareReturnsCoarseAndRefines()
{
    QVERIFY(setPrefs(false, 8, 4, m_wallpaperA));
    QStringList events;
    CoordinatorHarness harness(&events);
    QSignalSpy ready(&harness.coordinator, &BackgroundCoordinator::backgroundReady);

    const ScreenInfo screen = makeScreen(11, QRect(0, 0, 80, 60));
    const auto backgrounds = harness.coordinator.prepareBackgrounds({screen});
    QVERIFY(backgrounds.contains(11));
    const BackgroundData initial = backgrounds.value(11);
    QCOMPARE(initial.mode, BackgroundMode::BlurTransition);
    QCOMPARE(initial.rendered.size(), workPixelSize(QSize(80, 60), 16));
    QCOMPARE(initial.source.pixelColor(0, 0), QColor(24, 160, 230));
    QCOMPARE(harness.capture.callCount(), 0);

    // 初始化期间不处理事件循环，精修结果只能在初始数据返回后消费。
    QCOMPARE(ready.count(), 0);
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 3000);
    const BackgroundData refined = qvariant_cast<BackgroundData>(ready.at(0).at(1));
    QCOMPARE(refined.mode, BackgroundMode::BlurTransition);
    QCOMPARE(refined.rendered.size(), workPixelSize(QSize(80, 60), 4));
    QCOMPARE(refined.source.pixelColor(0, 0), QColor(24, 160, 230));
    QCOMPARE(refined.targetLogicalSize, QSize(80, 60));
    QCOMPARE(harness.processor->outstandingCount(), 0);
}

void TestBackgroundCoordinator::testDynamicPrepareUsesCoarseAndRefines()
{
    QVERIFY(setPrefs(true, 8, 4, m_wallpaperA));
    QStringList events;
    CoordinatorHarness harness(&events);
    QSignalSpy ready(&harness.coordinator, &BackgroundCoordinator::backgroundReady);

    const ScreenInfo screen = makeScreen(11, QRect(0, 0, 80, 60), 2.0);
    const auto backgrounds = harness.coordinator.prepareBackgrounds({screen});
    QVERIFY(backgrounds.contains(11));
    const BackgroundData initial = backgrounds.value(11);
    QCOMPARE(initial.mode, BackgroundMode::FixedImage);
    QVERIFY(initial.fillWindow);
    QCOMPARE(initial.transition, BackgroundTransition::Immediate);
    QCOMPARE(initial.rendered.size(), workPixelSize(QSize(160, 120), 16));
    QCOMPARE(harness.capture.callCount(11), 1);

    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 3000);
    const BackgroundData refined = qvariant_cast<BackgroundData>(ready.at(0).at(1));
    QCOMPARE(refined.mode, BackgroundMode::FixedImage);
    QVERIFY(refined.fillWindow);
    QCOMPARE(refined.transition, BackgroundTransition::Immediate);
    QCOMPARE(refined.rendered.size(), workPixelSize(QSize(160, 120), 4));
    QCOMPARE(harness.capture.callCount(11), 1);
    QCOMPARE(harness.processor->outstandingCount(), 0);
}

void TestBackgroundCoordinator::testDynamicPrecheckRejectsWithoutCapture()
{
    QVERIFY(setPrefs(true, 8, 4, m_wallpaperA));
    QStringList events;
    CoordinatorHarness harness(&events);
    QSignalSpy ready(&harness.coordinator, &BackgroundCoordinator::backgroundReady);

    const ScreenInfo screen = makeScreen(11, QRect(0, 0, -1, 60));
    const auto backgrounds = harness.coordinator.prepareBackgrounds({screen});
    QVERIFY(backgrounds.contains(11));
    QCOMPARE(backgrounds.value(11).mode, BackgroundMode::FixedImage);
    QCOMPARE(harness.capture.callCount(), 0);
    QCOMPARE(harness.processor->outstandingCount(), 0);

    QCoreApplication::processEvents();
    QCOMPARE(ready.count(), 0);
}

void TestBackgroundCoordinator::testCaptureFailureFallsBackToStatic()
{
    QVERIFY(setPrefs(true, 8, 4, m_wallpaperA));
    QStringList events;
    CoordinatorHarness harness(&events);
    QSignalSpy ready(&harness.coordinator, &BackgroundCoordinator::backgroundReady);
    harness.capture.failFor(11);

    const ScreenInfo screen = makeScreen(11, QRect(0, 0, 80, 60));
    const auto backgrounds = harness.coordinator.prepareBackgrounds({screen});
    QVERIFY(backgrounds.contains(11));
    const BackgroundData initial = backgrounds.value(11);
    QCOMPARE(initial.mode, BackgroundMode::BlurTransition);
    QCOMPARE(initial.source.pixelColor(0, 0), QColor(24, 160, 230));
    QCOMPARE(harness.capture.callCount(11), 1);

    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 3000);
    const BackgroundData refined = qvariant_cast<BackgroundData>(ready.at(0).at(1));
    QCOMPARE(refined.mode, BackgroundMode::BlurTransition);
    QCOMPARE(refined.rendered.size(), workPixelSize(QSize(80, 60), 4));
}

void TestBackgroundCoordinator::testDynamicCoarseFailureKeepsBlackUntilFine()
{
    QVERIFY(setPrefs(true, 8, 4, m_wallpaperA));
    QStringList events;
    CoordinatorHarness harness(&events, failCoarseBlur);
    QSignalSpy ready(&harness.coordinator, &BackgroundCoordinator::backgroundReady);

    const ScreenInfo screen = makeScreen(11, QRect(0, 0, 80, 60));
    const auto backgrounds = harness.coordinator.prepareBackgrounds({screen});
    const BackgroundData initial = backgrounds.value(11);
    QCOMPARE(initial.mode, BackgroundMode::FixedImage);
    QCOMPARE(initial.rendered.size(), QSize(1, 1));
    QCOMPARE(initial.rendered.pixelColor(0, 0), QColor(Qt::black));

    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 3000);
    const BackgroundData refined = qvariant_cast<BackgroundData>(ready.at(0).at(1));
    QCOMPARE(refined.mode, BackgroundMode::FixedImage);
    QCOMPARE(refined.transition, BackgroundTransition::FadeFromBlack);
    QCOMPARE(refined.rendered.size(), workPixelSize(QSize(80, 60), 4));
}

void TestBackgroundCoordinator::testDynamicFineFailureRetainsCoarse()
{
    QVERIFY(setPrefs(true, 8, 4, m_wallpaperA));
    QStringList events;
    CoordinatorHarness harness(&events, failFineBlur);
    QSignalSpy ready(&harness.coordinator, &BackgroundCoordinator::backgroundReady);

    const ScreenInfo screen = makeScreen(11, QRect(0, 0, 80, 60));
    const auto backgrounds = harness.coordinator.prepareBackgrounds({screen});
    QCOMPARE(backgrounds.value(11).mode, BackgroundMode::FixedImage);
    QVERIFY(!backgrounds.value(11).rendered.isNull());

    QTRY_COMPARE_WITH_TIMEOUT(harness.processor->outstandingCount(), 0, 3000);
    QCoreApplication::processEvents();
    QCOMPARE(ready.count(), 0);
}

void TestBackgroundCoordinator::testDynamicCoarseAndFineFailureFallsBackToStatic()
{
    QVERIFY(setPrefs(true, 8, 4, m_wallpaperA));
    QStringList events;
    CoordinatorHarness harness(&events, failAllBlur);
    QSignalSpy ready(&harness.coordinator, &BackgroundCoordinator::backgroundReady);

    const ScreenInfo screen = makeScreen(11, QRect(0, 0, 80, 60));
    const auto backgrounds = harness.coordinator.prepareBackgrounds({screen});
    QCOMPARE(backgrounds.value(11).mode, BackgroundMode::FixedImage);
    QCOMPARE(harness.capture.callCount(11), 1);

    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 3000);
    const BackgroundData fallback = qvariant_cast<BackgroundData>(ready.at(0).at(1));
    QCOMPARE(fallback.mode, BackgroundMode::BlurTransition);
    QCOMPARE(fallback.source.pixelColor(0, 0), QColor(24, 160, 230));
    QCOMPARE(harness.capture.callCount(11), 1);

    QTRY_COMPARE_WITH_TIMEOUT(harness.processor->outstandingCount(), 0, 3000);
    QCoreApplication::processEvents();
    QCOMPARE(ready.count(), 1);
}

void TestBackgroundCoordinator::testStaticFineFailureKeepsClearWallpaper()
{
    QVERIFY(setPrefs(false, 8, 4, m_wallpaperA));
    QStringList events;
    CoordinatorHarness harness(&events, failFineBlur);
    QSignalSpy ready(&harness.coordinator, &BackgroundCoordinator::backgroundReady);

    const ScreenInfo screen = makeScreen(11, QRect(0, 0, 80, 60));
    const auto backgrounds = harness.coordinator.prepareBackgrounds({screen});
    QCOMPARE(backgrounds.value(11).mode, BackgroundMode::BlurTransition);
    QVERIFY(!backgrounds.value(11).rendered.isNull());

    QTRY_COMPARE_WITH_TIMEOUT(harness.processor->outstandingCount(), 0, 3000);
    QCoreApplication::processEvents();
    QCOMPARE(ready.count(), 0);
}

void TestBackgroundCoordinator::testFineSubmitRejectedKeepsCoarse()
{
    QVERIFY(setPrefs(true, 8, 4, m_wallpaperA));
    QStringList events;
    CoordinatorHarness harness(&events, copyBlur, BackgroundProcessor::Limits(1, 9000000, 8192, 100));
    QSignalSpy ready(&harness.coordinator, &BackgroundCoordinator::backgroundReady);

    const ScreenInfo first = makeScreen(11, QRect(0, 0, 80, 60));
    const ScreenInfo second = makeScreen(22, QRect(80, 0, 160, 120));
    const auto backgrounds = harness.coordinator.prepareBackgrounds({first, second});
    QCOMPARE(backgrounds.value(11).mode, BackgroundMode::FixedImage);
    QCOMPARE(backgrounds.value(22).mode, BackgroundMode::FixedImage);
    QVERIFY(!backgrounds.value(22).rendered.isNull());
    QCOMPARE(backgrounds.value(22).rendered.size(), workPixelSize(QSize(160, 120), 16));

    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 3000);
    QCOMPARE(qvariant_cast<ScreenToken>(ready.at(0).at(0)), ScreenToken(11));
    QCOMPARE(harness.processor->outstandingCount(), 0);
}

void TestBackgroundCoordinator::testStaticLargeTargetAllowsCoarse()
{
    QVERIFY(setPrefs(false, 8, 1, m_wallpaperA));
    QStringList events;
    CoordinatorHarness harness(&events);
    QSignalSpy ready(&harness.coordinator, &BackgroundCoordinator::backgroundReady);

    const ScreenInfo screen = makeScreen(11, QRect(0, 0, 4000, 2500));
    const auto backgrounds = harness.coordinator.prepareBackgrounds({screen});
    const BackgroundData initial = backgrounds.value(11);
    QCOMPARE(initial.mode, BackgroundMode::BlurTransition);
    QVERIFY(!initial.rendered.isNull());
    QCOMPARE(initial.rendered.size(), workPixelSize(QSize(4000, 2500), 16));
    QCOMPARE(harness.processor->outstandingCount(), 0);

    QCoreApplication::processEvents();
    QCOMPARE(ready.count(), 0);
}

void TestBackgroundCoordinator::testProcessorStartFailureKeepsActivation()
{
    QVERIFY(setPrefs(true, 8, 4, m_wallpaperA));
    QStringList events;
    CoordinatorHarness harness(&events, copyBlur, BackgroundProcessor::Limits(0, 9000000, 8192, 100));
    QSignalSpy ready(&harness.coordinator, &BackgroundCoordinator::backgroundReady);

    const ScreenInfo screen = makeScreen(11, QRect(0, 0, 80, 60));
    const auto backgrounds = harness.coordinator.prepareBackgrounds({screen});
    QVERIFY(backgrounds.contains(11));
    QCOMPARE(backgrounds.value(11).mode, BackgroundMode::BlurTransition);
    QCOMPARE(backgrounds.value(11).source.pixelColor(0, 0), QColor(24, 160, 230));
    QCOMPARE(harness.capture.callCount(), 0);

    QCoreApplication::processEvents();
    QCOMPARE(ready.count(), 0);
    QCOMPARE(harness.processor->outstandingCount(), 0);
}

void TestBackgroundCoordinator::testLateResultAfterClearIgnored()
{
    QVERIFY(setPrefs(true, 8, 4, m_wallpaperA));
    QStringList events;
    BlurGate gate;
    CoordinatorHarness harness(&events,
                               [&gate](const QImage& source, int radius)
                               { return gate(source, radius); });
    QSignalSpy ready(&harness.coordinator, &BackgroundCoordinator::backgroundReady);
    GateRelease gateRelease(gate.release);

    const ScreenInfo screen = makeScreen(11, QRect(0, 0, 80, 60));
    harness.coordinator.prepareBackgrounds({screen});
    QVERIFY(gate.started.tryAcquire(1, 3000));

    harness.coordinator.clearBackgrounds();
    gate.release.release(1);
    QTRY_COMPARE_WITH_TIMEOUT(harness.processor->outstandingCount(), 0, 3000);
    QCoreApplication::processEvents();
    QCOMPARE(ready.count(), 0);
}

void TestBackgroundCoordinator::testPrepareStaticBackgroundUsesCycleSnapshot()
{
    QVERIFY(setPrefs(false, 8, 4, m_wallpaperA));
    QStringList events;
    CoordinatorHarness harness(&events);
    QSignalSpy ready(&harness.coordinator, &BackgroundCoordinator::backgroundReady);

    const ScreenInfo screen = makeScreen(11, QRect(0, 0, 80, 60));
    auto backgrounds = harness.coordinator.prepareBackgrounds({screen});
    QCOMPARE(backgrounds.value(11).source.pixelColor(0, 0), QColor(24, 160, 230));
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 3000);

    QVERIFY(setPrefs(false, 8, 4, m_wallpaperB));
    const BackgroundData hotplug =
        harness.coordinator.prepareStaticBackground(11, QSize(160, 120));
    QCOMPARE(hotplug.mode, BackgroundMode::BlurTransition);
    QCOMPARE(hotplug.source.pixelColor(0, 0), QColor(24, 160, 230));
    QCOMPARE(hotplug.rendered.size(), workPixelSize(QSize(160, 120), 16));

    harness.coordinator.clearBackgrounds();
    backgrounds = harness.coordinator.prepareBackgrounds({screen});
    QCOMPARE(backgrounds.value(11).source.pixelColor(0, 0), QColor(220, 40, 160));
}

void TestBackgroundCoordinator::testForgetScreenIgnoresRunningResult()
{
    QVERIFY(setPrefs(true, 8, 4, m_wallpaperA));
    QStringList events;
    BlurGate gate;
    CoordinatorHarness harness(&events,
                               [&gate](const QImage& source, int radius)
                               { return gate(source, radius); });
    QSignalSpy ready(&harness.coordinator, &BackgroundCoordinator::backgroundReady);
    GateRelease gateRelease(gate.release);

    const ScreenInfo screen = makeScreen(11, QRect(0, 0, 80, 60));
    harness.coordinator.prepareBackgrounds({screen});
    QVERIFY(gate.started.tryAcquire(1, 3000));

    harness.coordinator.forgetScreen(11);
    gate.release.release(1);
    QTRY_COMPARE_WITH_TIMEOUT(harness.processor->outstandingCount(), 0, 3000);
    QCoreApplication::processEvents();
    QCOMPARE(ready.count(), 0);
}

void TestBackgroundCoordinator::testPrepareStaticBackgroundReplacesPendingRequest()
{
    QVERIFY(setPrefs(false, 8, 4, m_wallpaperA));
    QStringList events;
    BlurGate gate;
    CoordinatorHarness harness(&events,
                               [&gate](const QImage& source, int radius)
                               { return gate(source, radius); });
    QSignalSpy ready(&harness.coordinator, &BackgroundCoordinator::backgroundReady);
    GateRelease gateRelease(gate.release);

    const ScreenInfo screen = makeScreen(11, QRect(0, 0, 80, 60));
    harness.coordinator.prepareBackgrounds({screen});
    QVERIFY(gate.started.tryAcquire(1, 3000));

    const BackgroundData hotplug =
        harness.coordinator.prepareStaticBackground(11, QSize(160, 120));
    QCOMPARE(hotplug.targetLogicalSize, QSize(160, 120));
    gate.release.release(1);
    QVERIFY(gate.started.tryAcquire(1, 3000));

    gate.release.release(1);
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 3000);
    const BackgroundData refined = qvariant_cast<BackgroundData>(ready.at(0).at(1));
    QCOMPARE(refined.targetLogicalSize, QSize(160, 120));
    QCOMPARE(refined.rendered.size(), workPixelSize(QSize(160, 120), 4));
    QTRY_COMPARE_WITH_TIMEOUT(harness.processor->outstandingCount(), 0, 3000);
}

QTEST_MAIN(TestBackgroundCoordinator)

#include "test-background-coordinator.moc"
