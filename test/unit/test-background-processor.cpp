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

#include "background-processor.h"

#include <QAbstractEventDispatcher>
#include <QAtomicInt>
#include <QColor>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QMutex>
#include <QMutexLocker>
#include <QPainter>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTest>
#include <QThread>
#include <QVector>
#include <QWaitCondition>

#include <thread>

using namespace Kiran::ScreenSaver;

namespace
{
const int kResultTimeout = 5000;

BlurTaskSpec makeSpec(const QSize& size, int radius = 8,
                      quint64 requestId = 1,
                      ScreenToken screen = 1)
{
    BlurTaskSpec spec;
    spec.id.requestId = requestId;
    spec.id.screenToken = screen;
    spec.expectedPixelSize = size;
    spec.radius = radius;
    return spec;
}

QImage makeSolidImage(const QSize& size, const QColor& color)
{
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(color);
    return image;
}

QImage makeHalfBlackWhite(const QSize& size)
{
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < image.height(); ++y)
    {
        QRgb* line = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x)
            line[x] = x < image.width() / 2 ? qRgb(0, 0, 0) : qRgb(255, 255, 255);
    }
    return image;
}

QImage makeMixedFrequency(const QSize& size)
{
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < image.height(); ++y)
    {
        QRgb* line = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x)
        {
            if (y < image.height() / 2)
            {
                const bool alternate = ((x / 2) + (y / 2)) % 2 == 0;
                line[x] = alternate ? qRgb(20, 40, 210) : qRgb(230, 220, 30);
            }
            else
            {
                line[x] = (x / 16) % 2 == 0 ? qRgb(10, 10, 10) : qRgb(245, 245, 245);
            }
        }
    }
    return image;
}

bool hasOpaqueAlpha(const QImage& input)
{
    if (input.isNull())
        return false;

    const QImage image = input.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < image.height(); ++y)
    {
        const QRgb* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x)
        {
            if (qAlpha(line[x]) != 255)
                return false;
        }
    }
    return true;
}

bool colorNear(const QColor& actual, const QColor& expected, int tolerance)
{
    return qAbs(actual.red() - expected.red()) <= tolerance &&
           qAbs(actual.green() - expected.green()) <= tolerance &&
           qAbs(actual.blue() - expected.blue()) <= tolerance;
}

BlurResult resultAt(const QSignalSpy& spy, int index)
{
    return qvariant_cast<BlurResult>(spy.at(index).at(0));
}

bool waitForPendingEvents(int timeout = 3000)
{
    QAbstractEventDispatcher* dispatcher = QAbstractEventDispatcher::instance();
    if (dispatcher == nullptr)
        return false;

    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeout)
    {
        if (dispatcher->hasPendingEvents())
            return true;
        QThread::msleep(5);
    }
    return dispatcher->hasPendingEvents();
}

// 受控 Worker 门：进入后阻塞到 release()，并独立通知“处理函数已返回”。
class ControlledBlur
{
public:
    explicit ControlledBlur(bool blockGui = true) : m_blockGui(blockGui) {}

    ~ControlledBlur() { release(); }

    QImage operator()(const QImage& source, int)
    {
        if (!m_blockGui &&
            QThread::currentThread() == QCoreApplication::instance()->thread())
            return source.copy();

        {
            QMutexLocker locker(&m_mutex);
            ++m_entered;
            m_condition.wakeAll();
            while (m_held)
                m_condition.wait(&m_mutex);
        }

        QImage result = source.copy();
        m_finished.release();
        return result;
    }

    bool waitForEntered(int count, int timeout = 3000)
    {
        QElapsedTimer timer;
        timer.start();
        QMutexLocker locker(&m_mutex);
        while (m_entered < count)
        {
            const int remaining = timeout - static_cast<int>(timer.elapsed());
            if (remaining <= 0 || !m_condition.wait(&m_mutex, remaining))
                break;
        }
        return m_entered >= count;
    }

    int enteredCount() const
    {
        QMutexLocker locker(&const_cast<QMutex&>(m_mutex));
        return m_entered;
    }

    bool waitForFinished(int timeout = 3000)
    {
        return m_finished.tryAcquire(1, timeout);
    }

    void release()
    {
        QMutexLocker locker(&m_mutex);
        m_held = false;
        m_condition.wakeAll();
    }

private:
    mutable QMutex m_mutex;
    QWaitCondition m_condition;
    QSemaphore m_finished;
    int m_entered = 0;
    bool m_held = true;
    bool m_blockGui = true;
};

// 保证断言提前返回时先放行 Worker，再析构 Processor。
class GateRelease
{
public:
    explicit GateRelease(ControlledBlur* gate) : m_gate(gate) {}
    ~GateRelease() { m_gate->release(); }

private:
    ControlledBlur* m_gate;
};
}  // namespace

class TestBackgroundProcessor : public QObject
{
    Q_OBJECT
private slots:
    void testBlurProducesOpaqueImage();
    void testDownsampleBlurUsesWorkSize();
    void testDownsampleUniformBlursWithoutDarkEdges();
    void testUniformImageBlursWithoutDarkEdges();
    void testDifferentRadiusChangesOutput();
    void testInvalidAndSmallImage();
    void testOutstandingAndImageLimits();
    void testRunningTaskCountsUntilDelivery();
    void testUndeliveredResultCountsUntilDelivery();
    void testQuotaRetainedDuringResultCallback();
    void testStopInsideResultCallback();
    void testCancelByRequest();
    void testFailureAndRepeatedCancel();
    void testStopWithPendingAndRunning();
    void testRadiusLimit();
    void testResultIdentityAndInvalidOutputs();
    void testStopAfterQueuedResult();
    void testStopBeforeStartAndRepeatedStop();
    void testInputNormalizationAndTransparency();
    void testOpaqueFormatEquivalence();
    void testRgb32OutputIsNormalized();
    void testCoarseRendering();
    void testCoarseRejectsInvalidInput();
    void testCoarseIndependentOfFineLimitsAndQuota();
    void testWallpaperCoverAndAlpha();
};

void TestBackgroundProcessor::testBlurProducesOpaqueImage()
{
    BackgroundProcessor processor;
    QVERIFY(processor.start());
    QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

    const QSize size(96, 64);
    const QImage boundary = makeHalfBlackWhite(size);
    const BlurTaskSpec spec = makeSpec(size, 8);
    QVERIFY(processor.validateTask(spec));
    QVERIFY(processor.submit(spec, boundary));
    QCOMPARE(processor.outstandingCount(), 1);

    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, kResultTimeout);
    const BlurResult result = resultAt(spy, 0);
    QVERIFY2(result.success(), qPrintable(result.error));
    QCOMPARE(result.image.size(), size);
    QCOMPARE(result.id.requestId, spec.id.requestId);
    QCOMPARE(result.id.screenToken, spec.id.screenToken);
    QVERIFY(hasOpaqueAlpha(result.image));
    QCOMPARE(processor.outstandingCount(), 0);

    const int middle = size.height() / 2;
    const int split = size.width() / 2;
    const int leftGray = qGray(result.image.pixel(split - 1, middle));
    const int rightGray = qGray(result.image.pixel(split, middle));
    QVERIFY2(leftGray > 0 && leftGray < 255,
             qPrintable(QStringLiteral("left boundary gray=%1").arg(leftGray)));
    QVERIFY2(rightGray > 0 && rightGray < 255,
             qPrintable(QStringLiteral("right boundary gray=%1").arg(rightGray)));
    QVERIFY(result.image != boundary);

    const QImage solid = makeSolidImage(size, QColor(128, 128, 128));
    const BlurTaskSpec solidSpec = makeSpec(size, 35, 1, 2);
    QVERIFY(processor.submit(solidSpec, solid));
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 2, kResultTimeout);
    const BlurResult solidResult = resultAt(spy, 1);
    QVERIFY2(solidResult.success(), qPrintable(solidResult.error));
    QCOMPARE(solidResult.id.requestId, solidSpec.id.requestId);
    QCOMPARE(solidResult.id.screenToken, solidSpec.id.screenToken);
    QVERIFY(hasOpaqueAlpha(solidResult.image));

    const QColor center(solidResult.image.pixel(size.width() / 2, size.height() / 2));
    const QList<QPoint> edgeSamples = {
        QPoint(4, size.height() / 2),
        QPoint(size.width() - 5, size.height() / 2),
        QPoint(size.width() / 2, 4),
        QPoint(size.width() / 2, size.height() - 5),
    };
    for (const QPoint& point : edgeSamples)
    {
        QVERIFY2(colorNear(QColor(solidResult.image.pixel(point)), center, 2),
                 qPrintable(QStringLiteral("edge sample %1,%2=%3 center=%4")
                                .arg(point.x())
                                .arg(point.y())
                                .arg(QColor(solidResult.image.pixel(point)).name())
                                .arg(center.name())));
    }
}

// 扩边复制的是边缘像素，纯色图模糊后应保持纯色；任何暗边都说明扩边或裁剪错位
void TestBackgroundProcessor::testDownsampleBlurUsesWorkSize()
{
    QAtomicInt observedRadius(-1);
    BackgroundProcessor processor(
        BackgroundProcessor::Limits(),
        [&observedRadius](const QImage& image, int radius)
        {
            observedRadius.storeRelease(radius);
            return image;
        });
    QVERIFY(processor.start());
    QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

    const QSize size(96, 64);
    const QImage source = makeSolidImage(size, QColor(80, 120, 160));
    BlurTaskSpec spec = makeSpec(size, 8);
    spec.downsampleFactor = 4;
    QVERIFY(processor.validateTask(spec));
    QVERIFY(processor.submit(spec, source));

    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, kResultTimeout);
    const BlurResult result = resultAt(spy, 0);
    QVERIFY2(result.success(), qPrintable(result.error));
    QCOMPARE(result.image.size(), QSize(24, 16));
    QCOMPARE(observedRadius.loadAcquire(), 2);
    QVERIFY(result.fillWindow);
    QVERIFY(hasOpaqueAlpha(result.image));
}

void TestBackgroundProcessor::testDownsampleUniformBlursWithoutDarkEdges()
{
    BackgroundProcessor processor;
    QVERIFY(processor.start());
    QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

    const QSize size(128, 96);
    QImage uniform(size, QImage::Format_ARGB32_Premultiplied);
    uniform.fill(QColor(200, 120, 40));

    BlurTaskSpec spec = makeSpec(size, 8);
    spec.downsampleFactor = 4;
    QVERIFY(processor.submit(spec, uniform));
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, kResultTimeout);

    const BlurResult result = resultAt(spy, 0);
    QVERIFY2(result.success(), qPrintable(result.error));
    QCOMPARE(result.image.size(), QSize(32, 24));
    for (int y = 0; y < result.image.height(); ++y)
    {
        for (int x = 0; x < result.image.width(); ++x)
        {
            const QColor pixel = result.image.pixelColor(x, y);
            const bool same = qAbs(pixel.red() - 200) <= 1 &&
                              qAbs(pixel.green() - 120) <= 1 &&
                              qAbs(pixel.blue() - 40) <= 1 &&
                              pixel.alpha() == 255;
            QVERIFY2(same, qPrintable(QStringLiteral("downsampled pixel (%1,%2)=(%3,%4,%5,%6)")
                                          .arg(x)
                                          .arg(y)
                                          .arg(pixel.red())
                                          .arg(pixel.green())
                                          .arg(pixel.blue())
                                          .arg(pixel.alpha())));
        }
    }
}

void TestBackgroundProcessor::testUniformImageBlursWithoutDarkEdges()
{
    BackgroundProcessor processor;
    QVERIFY(processor.start());
    QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

    const QSize size(64, 48);
    QImage uniform(size, QImage::Format_ARGB32_Premultiplied);
    uniform.fill(QColor(200, 120, 40));

    const BlurTaskSpec spec = makeSpec(size, 8);
    QVERIFY(processor.submit(spec, uniform));
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, kResultTimeout);

    const BlurResult result = resultAt(spy, 0);
    QVERIFY2(result.success(), qPrintable(result.error));
    QCOMPARE(result.image.size(), size);

    for (int y = 0; y < size.height(); ++y)
    {
        for (int x = 0; x < size.width(); ++x)
        {
            const QColor pixel = result.image.pixelColor(x, y);
            const bool same = qAbs(pixel.red() - 200) <= 1 &&
                              qAbs(pixel.green() - 120) <= 1 &&
                              qAbs(pixel.blue() - 40) <= 1 &&
                              pixel.alpha() == 255;
            QVERIFY2(same, qPrintable(QStringLiteral("edge pixel (%1,%2)=(%3,%4,%5,%6)")
                                          .arg(x)
                                          .arg(y)
                                          .arg(pixel.red())
                                          .arg(pixel.green())
                                          .arg(pixel.blue())
                                          .arg(pixel.alpha())));
        }
    }
}

void TestBackgroundProcessor::testDifferentRadiusChangesOutput()
{
    BackgroundProcessor processor;
    QVERIFY(processor.start());
    QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

    const QSize size(96, 64);
    const QImage source = makeMixedFrequency(size);

    QVERIFY(processor.submit(makeSpec(size, 8, 1, 1), source));
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, kResultTimeout);
    const QImage smallRadius = resultAt(spy, 0).image;
    QVERIFY(!smallRadius.isNull());

    QVERIFY(processor.submit(makeSpec(size, 35, 1, 1), source));
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 2, kResultTimeout);
    const QImage largeRadius = resultAt(spy, 1).image;
    QVERIFY(!largeRadius.isNull());

    QCOMPARE(smallRadius.size(), size);
    QCOMPARE(largeRadius.size(), size);
    QVERIFY(hasOpaqueAlpha(smallRadius));
    QVERIFY(hasOpaqueAlpha(largeRadius));

    qint64 highDifference = 0;
    qint64 lowDifference = 0;
    int changedHighPixels = 0;
    int changedLowPixels = 0;
    qint64 maxHighDifference = 0;
    qint64 maxLowDifference = 0;
    for (int y = 0; y < size.height(); ++y)
    {
        for (int x = 0; x < size.width(); ++x)
        {
            const QColor a(smallRadius.pixel(x, y));
            const QColor b(largeRadius.pixel(x, y));
            const qint64 difference = qAbs(a.red() - b.red()) +
                                      qAbs(a.green() - b.green()) +
                                      qAbs(a.blue() - b.blue());
            if (y < size.height() / 2)
            {
                highDifference += difference;
                maxHighDifference = qMax(maxHighDifference, difference);
                if (difference > 3)
                    ++changedHighPixels;
            }
            else
            {
                lowDifference += difference;
                maxLowDifference = qMax(maxLowDifference, difference);
                if (difference > 3)
                    ++changedLowPixels;
            }
        }
    }

    const qint64 regionPixels = qint64(size.width()) * (size.height() / 2);
    QVERIFY2(highDifference > regionPixels,
             qPrintable(QStringLiteral("high-frequency difference=%1").arg(highDifference)));
    QVERIFY2(lowDifference > regionPixels,
             qPrintable(QStringLiteral("low-frequency difference=%1").arg(lowDifference)));
    QVERIFY2(maxHighDifference >= 6,
             qPrintable(QStringLiteral("max high difference=%1").arg(maxHighDifference)));
    QVERIFY2(maxLowDifference >= 6,
             qPrintable(QStringLiteral("max low difference=%1").arg(maxLowDifference)));
    QVERIFY2(changedHighPixels > regionPixels / 10,
             qPrintable(QStringLiteral("changed high pixels=%1").arg(changedHighPixels)));
    QVERIFY2(changedLowPixels > regionPixels / 10,
             qPrintable(QStringLiteral("changed low pixels=%1").arg(changedLowPixels)));
}

void TestBackgroundProcessor::testInvalidAndSmallImage()
{
    {
        // 构造只准备对象，首次 start 才创建运行中的 Worker；重复 start 幂等。
        BackgroundProcessor idle;
        QVERIFY(idle.validateTask(makeSpec(QSize(8, 8), 8)));
        QVERIFY(!idle.submit(makeSpec(QSize(8, 8), 8),
                             makeSolidImage(QSize(8, 8), QColor(Qt::blue))));
        QVERIFY(idle.start());
        QVERIFY(idle.start());
    }

    BackgroundProcessor processor;
    QVERIFY(processor.start());
    QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);
    const QSize size(1, 1);

    QVERIFY(!processor.validateTask(makeSpec(QSize(), 8)));
    QVERIFY(!processor.validateTask(makeSpec(QSize(-1, 4), 8)));
    QVERIFY(!processor.validateTask(makeSpec(size, 0)));
    QVERIFY(!processor.validateTask(makeSpec(size, -1)));
    QVERIFY(!processor.submit(makeSpec(size, 8), QImage()));
    QCOMPARE(processor.outstandingCount(), 0);

    const BlurTaskSpec grayscaleSpec = makeSpec(QSize(8, 8), 8);
    QImage grayscale(8, 8, QImage::Format_Grayscale8);
    grayscale.fill(100);
    QVERIFY(processor.validateTask(grayscaleSpec));
    QVERIFY(!processor.submit(grayscaleSpec, grayscale));
    QCOMPARE(processor.outstandingCount(), 0);

    const QImage small = makeSolidImage(size, QColor(128, 128, 128));
    QVERIFY(processor.submit(makeSpec(size, 1), small));
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, kResultTimeout);
    const BlurResult result = resultAt(spy, 0);
    QVERIFY2(result.success(), qPrintable(result.error));
    QCOMPARE(result.image.size(), size);
    QVERIFY(hasOpaqueAlpha(result.image));
    QCOMPARE(processor.outstandingCount(), 0);
}

void TestBackgroundProcessor::testOutstandingAndImageLimits()
{
    ControlledBlur gate;
    BackgroundProcessor processor(BackgroundProcessor::Limits(2, 10000, 256),
                                  [&gate](const QImage& source, int radius)
                                  {
                                      return gate(source, radius);
                                  });
    GateRelease release(&gate);
    QVERIFY(processor.start());
    QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

    const QSize size(40, 30);
    const QImage image = makeSolidImage(size, QColor(80, 120, 160));
    QVERIFY(processor.submit(makeSpec(size, 8, 1, 1), image));
    QVERIFY(processor.submit(makeSpec(size, 8, 2, 2), image));
    QCOMPARE(processor.outstandingCount(), 2);

    QVERIFY(processor.validateTask(makeSpec(size, 8, 1, 3)));
    QVERIFY(!processor.submit(makeSpec(size, 8, 1, 3), image));
    QCOMPARE(processor.outstandingCount(), 2);

    // 预计尺寸必须为 ±1px 取整后的最大物理尺寸预留余量
    QVERIFY(!processor.validateTask(makeSpec(QSize(256, 1), 8)));
    QVERIFY(!processor.validateTask(makeSpec(QSize(100, 100), 8)));
    QCOMPARE(processor.outstandingCount(), 2);

    QVERIFY(gate.waitForEntered(1));
    processor.cancelAllPending();
    QCOMPARE(processor.outstandingCount(), 1);
    gate.release();
    QTRY_COMPARE_WITH_TIMEOUT(processor.outstandingCount(), 0, kResultTimeout);
    QCOMPARE(spy.count(), 1);
    QVERIFY(processor.validateTask(makeSpec(size, 8, 1, 1)));

    // 提交阶段仍按实际图像复核容差、单边及格式
    QVERIFY(!processor.submit(makeSpec(size, 8, 1, 1),
                              makeSolidImage(QSize(42, 32), QColor(Qt::red))));
    QVERIFY(!processor.submit(makeSpec(QSize(255, 1), 8, 1, 1),
                              makeSolidImage(QSize(257, 1), QColor(Qt::red))));
    QCOMPARE(processor.outstandingCount(), 0);

    QImage wrongFormat(40, 30, QImage::Format_Grayscale8);
    wrongFormat.fill(50);
    QVERIFY(!processor.submit(makeSpec(size, 8, 1, 1), wrongFormat));
    QCOMPARE(processor.outstandingCount(), 0);

    // 默认上限：4K 与 8191×1080 通过；8192 宽度按 +1px 预检后超单边上限。
    // DPR2×4K 和 8192×1200 分别超过像素/单边边界。
    BackgroundProcessor defaultProcessor;
    QVERIFY(defaultProcessor.start());
    QVERIFY(defaultProcessor.validateTask(makeSpec(QSize(3840, 2160), 35)));
    QVERIFY(defaultProcessor.validateTask(makeSpec(QSize(8191, 1080), 35)));
    QVERIFY(!defaultProcessor.validateTask(makeSpec(QSize(8192, 1080), 35)));
    QVERIFY(!defaultProcessor.validateTask(makeSpec(QSize(7680, 4320), 35)));
    QVERIFY(!defaultProcessor.validateTask(makeSpec(QSize(8192, 1200), 35)));
}

void TestBackgroundProcessor::testRunningTaskCountsUntilDelivery()
{
    ControlledBlur gate;
    BackgroundProcessor processor(BackgroundProcessor::Limits(1, 10000, 256),
                                  [&gate](const QImage& source, int radius)
                                  {
                                      return gate(source, radius);
                                  });
    GateRelease release(&gate);
    QVERIFY(processor.start());
    QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

    const QSize size(32, 24);
    const QImage image = makeSolidImage(size, QColor(Qt::darkCyan));
    const BlurTaskSpec first = makeSpec(size, 8, 1, 1);
    const BlurTaskSpec second = makeSpec(size, 8, 1, 2);

    QVERIFY(processor.submit(first, image));
    QVERIFY(gate.waitForEntered(1));
    QCOMPARE(processor.outstandingCount(), 1);
    QVERIFY(processor.validateTask(second));
    QVERIFY(!processor.submit(second, image));

    gate.release();
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, kResultTimeout);
    QVERIFY(resultAt(spy, 0).success());
    QCOMPARE(processor.outstandingCount(), 0);
    QVERIFY(processor.validateTask(second));
}

void TestBackgroundProcessor::testUndeliveredResultCountsUntilDelivery()
{
    ControlledBlur gate;
    BackgroundProcessor processor(BackgroundProcessor::Limits(1, 10000, 256),
                                  [&gate](const QImage& source, int radius)
                                  {
                                      return gate(source, radius);
                                  });
    GateRelease release(&gate);
    QVERIFY(processor.start());
    QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

    const QSize size(32, 24);
    const QImage image = makeSolidImage(size, QColor(Qt::darkMagenta));
    QVERIFY(processor.submit(makeSpec(size, 8, 1, 1), image));
    QVERIFY(gate.waitForEntered(1));
    gate.release();
    QVERIFY(gate.waitForFinished());

    // 不处理 GUI 事件，只等待 queued event 出现；额度仍被结果占用。
    QVERIFY(waitForPendingEvents());
    QCOMPARE(spy.count(), 0);
    QCOMPARE(processor.outstandingCount(), 1);
    QVERIFY(processor.validateTask(makeSpec(size, 8, 1, 2)));
    QVERIFY(!processor.submit(makeSpec(size, 8, 1, 2), image));

    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, kResultTimeout);
    QCOMPARE(processor.outstandingCount(), 0);
    QVERIFY(processor.validateTask(makeSpec(size, 8, 1, 2)));
}

void TestBackgroundProcessor::testQuotaRetainedDuringResultCallback()
{
    BackgroundProcessor processor(
        BackgroundProcessor::Limits(1, 10000, 256),
        [](const QImage& source, int) { return source.copy(); });
    QVERIFY(processor.start());

    const QSize size(32, 24);
    const QImage image = makeSolidImage(size, QColor(Qt::darkYellow));
    const BlurTaskSpec second = makeSpec(size, 8, 2, 1);
    bool callbackRan = false;
    bool acceptedInsideCallback = true;
    int countInsideCallback = -1;
    connect(&processor, &BackgroundProcessor::resultReady, &processor,
            [&](const BlurResult&)
            {
                callbackRan = true;
                countInsideCallback = processor.outstandingCount();
                acceptedInsideCallback = processor.submit(second, image);
            },
            Qt::DirectConnection);

    QVERIFY(processor.submit(makeSpec(size, 8, 1, 1), image));
    QTRY_VERIFY_WITH_TIMEOUT(callbackRan, kResultTimeout);

    // 回调期间当前结果仍占用额度，回调返回后才释放。
    QCOMPARE(countInsideCallback, 1);
    QVERIFY(!acceptedInsideCallback);
    QCOMPARE(processor.outstandingCount(), 0);
    QVERIFY(processor.submit(second, image));
    QTRY_COMPARE_WITH_TIMEOUT(processor.outstandingCount(), 0, kResultTimeout);
}

void TestBackgroundProcessor::testStopInsideResultCallback()
{
    BackgroundProcessor processor(
        BackgroundProcessor::Limits(1, 10000, 256),
        [](const QImage& source, int) { return source.copy(); });
    QVERIFY(processor.start());

    bool callbackRan = false;
    connect(&processor, &BackgroundProcessor::resultReady, &processor,
            [&](const BlurResult&)
            {
                callbackRan = true;
                processor.stop();
            },
            Qt::DirectConnection);

    const QSize size(32, 24);
    const QImage image = makeSolidImage(size, QColor(Qt::darkRed));
    QVERIFY(processor.submit(makeSpec(size, 8, 1, 1), image));
    QTRY_VERIFY_WITH_TIMEOUT(callbackRan, kResultTimeout);

    // 回调内清零后不得再扣减为负数，处理器保持停止状态。
    QCOMPARE(processor.outstandingCount(), 0);
    QVERIFY(!processor.submit(makeSpec(size, 8, 2, 1), image));
}

void TestBackgroundProcessor::testCancelByRequest()
{
    ControlledBlur gate;
    BackgroundProcessor processor(BackgroundProcessor::Limits(4, 10000, 256),
                                  [&gate](const QImage& source, int radius)
                                  {
                                      return gate(source, radius);
                                  });
    GateRelease release(&gate);
    QVERIFY(processor.start());
    QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

    const QSize size(32, 24);
    const QImage image = makeSolidImage(size, QColor(Qt::darkBlue));
    QVERIFY(processor.submit(makeSpec(size, 8, 1, 1), image));
    QVERIFY(processor.submit(makeSpec(size, 8, 2, 1), image));
    QVERIFY(processor.submit(makeSpec(size, 8, 0, 2), image));
    QVERIFY(processor.submit(makeSpec(size, 8, 4, 2), image));
    QCOMPARE(processor.outstandingCount(), 4);

    QVERIFY(gate.waitForEntered(1));
    processor.cancel(2);
    QCOMPARE(processor.outstandingCount(), 3);
    processor.cancel(99);
    QCOMPARE(processor.outstandingCount(), 3);
    processor.cancel(0);
    QCOMPARE(processor.outstandingCount(), 2);
    processor.cancelAllPending();
    QCOMPARE(processor.outstandingCount(), 1);

    // 运行中任务不因按请求取消或清空排队队列被扣减
    processor.cancel(1);
    QCOMPARE(processor.outstandingCount(), 1);
    processor.cancelAllPending();
    QCOMPARE(processor.outstandingCount(), 1);

    gate.release();
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, kResultTimeout);
    QCOMPARE(processor.outstandingCount(), 0);
}

void TestBackgroundProcessor::testFailureAndRepeatedCancel()
{
    {
        BackgroundProcessor processor(
            BackgroundProcessor::Limits(1, 10000, 256),
            [](const QImage& source, int)
            {
                if (source.pixelColor(0, 0) == QColor(Qt::red))
                    return QImage();
                return source.copy();
            });
        QVERIFY(processor.start());
        QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

        const QSize size(32, 24);
        const QImage red = makeSolidImage(size, QColor(Qt::red));
        QVERIFY(processor.submit(makeSpec(size, 8, 1, 1), red));
        QCOMPARE(processor.outstandingCount(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, kResultTimeout);
        const BlurResult failed = resultAt(spy, 0);
        QVERIFY(!failed.success());
        QVERIFY(failed.image.isNull());
        QVERIFY(!failed.error.isEmpty());
        QCOMPARE(failed.id.requestId, quint64(1));
        QCOMPARE(failed.id.screenToken, ScreenToken(1));
        QCOMPARE(processor.outstandingCount(), 0);
        QVERIFY(processor.validateTask(makeSpec(size, 8, 1, 2)));

        QVERIFY(!processor.submit(makeSpec(size, 0, 1, 2), red));
        QCOMPARE(processor.outstandingCount(), 0);
    }

    {
        ControlledBlur gate;
        BackgroundProcessor processor(BackgroundProcessor::Limits(2, 10000, 256),
                                      [&gate](const QImage& source, int radius)
                                      {
                                          return gate(source, radius);
                                      });
        GateRelease release(&gate);
        QVERIFY(processor.start());
        QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

        const QSize size(32, 24);
        const QImage image = makeSolidImage(size, QColor(Qt::darkGreen));
        QVERIFY(processor.submit(makeSpec(size, 8, 1, 1), image));
        QVERIFY(gate.waitForEntered(1));
        QVERIFY(processor.submit(makeSpec(size, 8, 2, 2), image));
        QCOMPARE(processor.outstandingCount(), 2);

        processor.cancelAllPending();
        QCOMPARE(processor.outstandingCount(), 1);
        processor.cancelAllPending();
        QCOMPARE(processor.outstandingCount(), 1);
        processor.cancel(1);
        QCOMPARE(processor.outstandingCount(), 1);

        gate.release();
        QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, kResultTimeout);
        QCOMPARE(processor.outstandingCount(), 0);
    }
}

void TestBackgroundProcessor::testStopWithPendingAndRunning()
{
    ControlledBlur gate;
    BackgroundProcessor processor(BackgroundProcessor::Limits(3, 10000, 256),
                                  [&gate](const QImage& source, int radius)
                                  {
                                      return gate(source, radius);
                                  });
    GateRelease release(&gate);
    QVERIFY(processor.start());
    QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

    const QSize size(32, 24);
    const QImage image = makeSolidImage(size, QColor(Qt::gray));
    QVERIFY(processor.submit(makeSpec(size, 8, 1, 1), image));
    QVERIFY(gate.waitForEntered(1));
    QVERIFY(processor.submit(makeSpec(size, 8, 2, 2), image));
    QVERIFY(processor.submit(makeSpec(size, 8, 3, 3), image));
    QCOMPARE(processor.outstandingCount(), 3);

    std::thread releaser([&gate]()
                         {
                             QThread::msleep(150);
                             gate.release();
                         });

    processor.stop();
    releaser.join();
    processor.cancel(2);
    processor.cancelAllPending();

    QCOMPARE(processor.outstandingCount(), 0);
    QCOMPARE(spy.count(), 0);
    QVERIFY(!processor.start());
    QVERIFY(!processor.validateTask(makeSpec(size, 8, 1, 4)));
    QVERIFY(!processor.submit(makeSpec(size, 8, 1, 4), image));

    QCoreApplication::sendPostedEvents(&processor, QEvent::MetaCall);
    QCOMPARE(spy.count(), 0);
}

void TestBackgroundProcessor::testRadiusLimit()
{
    BackgroundProcessor processor;
    QVERIFY(processor.start());
    QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

    const QSize size(8, 8);
    QVERIFY(!processor.validateTask(makeSpec(size, 0)));
    QVERIFY(!processor.validateTask(makeSpec(size, 101)));
    QVERIFY(processor.validateTask(makeSpec(size, 100)));
    QVERIFY(processor.submit(makeSpec(size, 100, 4, 5),
                             makeSolidImage(size, QColor(90, 110, 130))));
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, kResultTimeout);
    const BlurResult result = resultAt(spy, 0);
    QVERIFY2(result.success(), qPrintable(result.error));
    QCOMPARE(result.id.requestId, quint64(4));
    QCOMPARE(result.id.screenToken, ScreenToken(5));
    QCOMPARE(processor.outstandingCount(), 0);

    // 注入构造可覆盖防御边界，但不影响默认值。
    BackgroundProcessor overridden(
        BackgroundProcessor::Limits(1, 10000, 256, 12),
        [](const QImage& source, int)
        {
            return source.copy();
        });
    QVERIFY(overridden.start());
    QVERIFY(overridden.validateTask(makeSpec(size, 12)));
    QVERIFY(!overridden.validateTask(makeSpec(size, 13)));
}

void TestBackgroundProcessor::testResultIdentityAndInvalidOutputs()
{
    BackgroundProcessor processor(
        BackgroundProcessor::Limits(4, 10000, 256),
        [](const QImage& source, int)
        {
            const QColor marker = source.pixelColor(0, 0);
            if (marker == QColor(Qt::red))
            {
                QImage wrongSize(1, 1, QImage::Format_ARGB32_Premultiplied);
                wrongSize.fill(Qt::red);
                return wrongSize;
            }
            if (marker == QColor(Qt::green))
            {
                QImage wrongFormat(source.size(), QImage::Format_Grayscale8);
                wrongFormat.fill(100);
                return wrongFormat;
            }
            if (marker == QColor(Qt::blue))
            {
                QImage transparent(source.size(), QImage::Format_ARGB32_Premultiplied);
                transparent.fill(QColor(10, 20, 30, 0));
                return transparent;
            }
            return source.copy();
        });
    QVERIFY(processor.start());
    QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

    const QSize size(24, 16);
    const QList<QColor> markers = {
        QColor(Qt::red),
        QColor(Qt::green),
        QColor(Qt::blue),
        QColor(Qt::black),
    };
    QList<BlurTaskSpec> specs;
    for (int index = 0; index < markers.size(); ++index)
    {
        BlurTaskSpec spec = makeSpec(size, 8, 10 + index,
                                     20 + index);
        specs.append(spec);
        QVERIFY(processor.submit(spec, makeSolidImage(size, markers.at(index))));
    }
    QCOMPARE(processor.outstandingCount(), 4);

    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 4, kResultTimeout);
    for (int index = 0; index < 4; ++index)
    {
        const BlurResult result = resultAt(spy, index);
        QCOMPARE(result.id.requestId, specs.at(index).id.requestId);
        QCOMPARE(result.id.screenToken, specs.at(index).id.screenToken);

        if (index < 3)
        {
            QVERIFY(!result.success());
            QVERIFY(result.image.isNull());
            QVERIFY(!result.error.isEmpty());
        }
        else
        {
            QVERIFY2(result.success(), qPrintable(result.error));
            QCOMPARE(result.image.size(), size);
            QVERIFY(hasOpaqueAlpha(result.image));
        }
    }
    QCOMPARE(processor.outstandingCount(), 0);
}

void TestBackgroundProcessor::testStopAfterQueuedResult()
{
    BackgroundProcessor processor(
        BackgroundProcessor::Limits(1, 10000, 256),
        [](const QImage& source, int)
        {
            return source.copy();
        });
    QVERIFY(processor.start());
    QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

    const QSize size(24, 16);
    QVERIFY(processor.submit(makeSpec(size, 8, 31, 32),
                             makeSolidImage(size, QColor(Qt::darkRed))));
    QVERIFY(waitForPendingEvents());
    QCOMPARE(spy.count(), 0);
    QCOMPARE(processor.outstandingCount(), 1);

    processor.stop();
    QCOMPARE(processor.outstandingCount(), 0);
    QCOMPARE(spy.count(), 0);

    // 已投递但尚未消费的结果在 stop 后仍不得转发。
    QCoreApplication::sendPostedEvents(&processor, QEvent::MetaCall);
    QCOMPARE(spy.count(), 0);
    QVERIFY(!processor.start());
}

void TestBackgroundProcessor::testStopBeforeStartAndRepeatedStop()
{
    BackgroundProcessor processor;
    processor.stop();
    processor.stop();

    const QImage image = makeSolidImage(QSize(8, 8), QColor(Qt::darkYellow));
    const BlurTaskSpec spec = makeSpec(QSize(8, 8), 8);
    QVERIFY(!processor.start());
    QVERIFY(!processor.validateTask(spec));
    QVERIFY(!processor.submit(spec, image));

    const BlurResult coarse = processor.renderCoarse(spec, image);
    QVERIFY(!coarse.success());
    QCOMPARE(coarse.id.requestId, spec.id.requestId);
    QVERIFY(coarse.fillWindow);
    QVERIFY(!coarse.error.isEmpty());
    QCOMPARE(processor.outstandingCount(), 0);
}

void TestBackgroundProcessor::testInputNormalizationAndTransparency()
{
    BackgroundProcessor processor;
    QVERIFY(processor.start());
    QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

    const QSize size(16, 16);
    QImage transparent(size, QImage::Format_ARGB32_Premultiplied);
    transparent.fill(QColor(0, 0, 0, 0));
    QVERIFY(processor.submit(makeSpec(size, 8, 41, 42), transparent));
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, kResultTimeout);
    QVERIFY(!resultAt(spy, 0).success());
    QCOMPARE(processor.outstandingCount(), 0);

    QImage dpr2 = makeSolidImage(size, QColor(120, 140, 160));
    dpr2.setDevicePixelRatio(2.0);
    const BlurTaskSpec dprSpec = makeSpec(size, 8, 44, 45);
    QVERIFY(processor.submit(dprSpec, dpr2));
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 2, kResultTimeout);
    const BlurResult result = resultAt(spy, 1);
    QVERIFY2(result.success(), qPrintable(result.error));
    QCOMPARE(result.image.size(), size);
    QCOMPARE(result.image.devicePixelRatio(), 1.0);
    QVERIFY(hasOpaqueAlpha(result.image));
    QCOMPARE(processor.outstandingCount(), 0);
}

void TestBackgroundProcessor::testOpaqueFormatEquivalence()
{
    BackgroundProcessor processor;
    QVERIFY(processor.start());
    QSignalSpy results(&processor, &BackgroundProcessor::resultReady);

    const QImage argb = makeMixedFrequency(QSize(160, 96));
    const QImage rgb = argb.convertToFormat(QImage::Format_RGB32);
    BlurTaskSpec spec = makeSpec(argb.size(), 32);
    spec.downsampleFactor = 4;
    const BlurResult coarse = processor.renderCoarse(spec, argb);
    QVERIFY(coarse.success());
    QCOMPARE(processor.renderCoarse(spec, rgb).image, coarse.image);

    QVERIFY(processor.submit(spec, argb));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), 1, kResultTimeout);
    ++spec.id.screenToken;
    QVERIFY(processor.submit(spec, rgb));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), 2, kResultTimeout);
    QVERIFY(resultAt(results, 0).success());
    QVERIFY(resultAt(results, 1).success());
    QCOMPARE(resultAt(results, 0).image, resultAt(results, 1).image);
}

void TestBackgroundProcessor::testRgb32OutputIsNormalized()
{
    BackgroundProcessor processor(
        BackgroundProcessor::Limits(1, 10000, 256),
        [](const QImage& source, int)
        {
            QImage rgb = source.convertToFormat(QImage::Format_RGB32);
            rgb.setDevicePixelRatio(2.0);
            return rgb;
        });
    QVERIFY(processor.start());
    QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

    const QSize size(24, 16);
    QVERIFY(processor.submit(makeSpec(size, 8, 7, 8),
                             makeSolidImage(size, QColor(40, 50, 60))));
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, kResultTimeout);

    const BlurResult result = resultAt(spy, 0);
    QVERIFY2(result.success(), qPrintable(result.error));
    QCOMPARE(result.image.format(), QImage::Format_ARGB32_Premultiplied);
    QCOMPARE(result.image.devicePixelRatio(), 1.0);
    QVERIFY(hasOpaqueAlpha(result.image));
    QCOMPARE(processor.outstandingCount(), 0);
}

void TestBackgroundProcessor::testCoarseRendering()
{
    const QSize size(160, 96);
    const QImage source = makeMixedFrequency(size);

    // 注入的模糊实现记录收到的尺寸与半径，用于确认粗采样确实先缩图再换算半径
    QVector<QSize> blurredSizes;
    QVector<int> blurredRadii;
    BackgroundProcessor processor(
        BackgroundProcessor::Limits(),
        [&blurredSizes, &blurredRadii](const QImage& image, int radius)
        {
            blurredSizes.append(image.size());
            blurredRadii.append(radius);
            return image.copy();
        });

    // 异步精修与粗采样同时存在：Worker 已启动不影响 GUI 线程同步粗采样
    QVERIFY(processor.start());
    QSignalSpy spy(&processor, &BackgroundProcessor::resultReady);

    const BlurTaskSpec fine = makeSpec(size, 32, 3, 7);
    const BlurResult coarse = processor.renderCoarse(fine, source);
    QVERIFY2(coarse.success(), qPrintable(coarse.error));
    QCOMPARE(coarse.id.requestId, quint64(3));
    QCOMPARE(coarse.id.screenToken, ScreenToken(7));
    QVERIFY(coarse.fillWindow);
    QCOMPARE(coarse.image.size(), QSize(10, 6));  // 160/16 x 96/16
    QCOMPARE(coarse.image.format(), QImage::Format_ARGB32_Premultiplied);
    QVERIFY(hasOpaqueAlpha(coarse.image));

    // 半径按 1/16 换算：round(32/16)=2，且模糊作用在粗图而非整屏
    QCOMPARE(int(blurredSizes.size()), 1);
    QCOMPARE(blurredSizes.front(), QSize(10, 6));
    QCOMPARE(blurredRadii.front(), 2);

    // 粗采样不投递异步结果、不占用在途额度
    QCOMPARE(spy.count(), 0);
    QCOMPARE(processor.outstandingCount(), 0);
}

void TestBackgroundProcessor::testCoarseRejectsInvalidInput()
{
    BackgroundProcessor processor;
    QVERIFY(processor.start());

    const QImage source = makeSolidImage(QSize(32, 32), QColor(10, 20, 30));

    // 未设置半径、越界半径：与精修共用同一半径边界
    QVERIFY(!processor.renderCoarse(makeSpec(QSize(32, 32), 0), source).success());
    QVERIFY(!processor.renderCoarse(makeSpec(QSize(32, 32), 101), source).success());
    // 空图与尺寸不符的输入
    QVERIFY(!processor.renderCoarse(makeSpec(QSize(32, 32), 8), QImage()).success());
    QVERIFY(!processor.renderCoarse(makeSpec(QSize(16, 16), 8), source).success());
    // 超过单图像素限制的期望尺寸（8K 单边）
    QVERIFY(!processor.renderCoarse(makeSpec(QSize(8192, 1080), 8), source).success());

    // 最近邻采样不会保留所有像素，必须在缩图前拒绝透明截图。
    QImage transparent = source;
    transparent.setPixelColor(1, 1, Qt::transparent);
    QVERIFY(!processor.renderCoarse(makeSpec(transparent.size(), 8), transparent).success());

    // 停止后不可再同步计算
    processor.stop();
    QVERIFY(!processor.renderCoarse(makeSpec(QSize(32, 32), 8), source).success());
}

void TestBackgroundProcessor::testCoarseIndependentOfFineLimitsAndQuota()
{
    ControlledBlur gate(false);
    BackgroundProcessor processor(BackgroundProcessor::Limits(1, 10000, 256),
                                  [&gate](const QImage& source, int radius)
                                  {
                                      return gate(source, radius);
                                  });
    GateRelease release(&gate);
    const QSize size(32, 32);
    const QImage image = makeSolidImage(size, QColor(70, 90, 110));
    BlurTaskSpec invalidFine = makeSpec(size, 8, 1, 1);
    invalidFine.downsampleFactor = 0;

    QVERIFY(!processor.validateTask(invalidFine));
    const BlurResult idleCoarse = processor.renderCoarse(invalidFine, image);
    QVERIFY2(idleCoarse.success(), qPrintable(idleCoarse.error));
    QCOMPARE(processor.outstandingCount(), 0);

    QVERIFY(processor.start());
    QVERIFY(processor.submit(makeSpec(size, 8, 2, 2), image));
    QVERIFY(gate.waitForEntered(1));
    QCOMPARE(processor.outstandingCount(), 1);

    const BlurResult fullCoarse = processor.renderCoarse(invalidFine, image);
    QVERIFY2(fullCoarse.success(), qPrintable(fullCoarse.error));
    QCOMPARE(processor.outstandingCount(), 1);

    gate.release();
    QTRY_COMPARE_WITH_TIMEOUT(processor.outstandingCount(), 0, kResultTimeout);
    QVERIFY(!processor.submit(invalidFine, image));
    QCOMPARE(processor.outstandingCount(), 0);
}

void TestBackgroundProcessor::testWallpaperCoverAndAlpha()
{
    QImage wallpaper(88, 20, QImage::Format_ARGB32_Premultiplied);
    wallpaper.fill(Qt::red);
    {
        QPainter painter(&wallpaper);
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(QRect(34, 0, 10, 20), Qt::transparent);
        painter.fillRect(QRect(44, 0, 10, 20), QColor(0, 255, 0, 128));
    }
    wallpaper.setDevicePixelRatio(2.0);

    BackgroundProcessor processor(BackgroundProcessor::Limits(),
                                  [](const QImage& image, int) { return image.copy(); });
    QVERIFY(processor.start());
    QSignalSpy results(&processor, &BackgroundProcessor::resultReady);
    BlurTaskSpec task = makeSpec(QSize(40, 40), 32);
    task.downsampleFactor = 4;
    task.staticWallpaper = true;

    const BlurResult coarse = processor.renderCoarse(task, wallpaper);
    QVERIFY2(coarse.success(), qPrintable(coarse.error));
    QCOMPARE(coarse.image.size(), QSize(2, 2));
    QVERIFY(hasOpaqueAlpha(coarse.image));

    QVERIFY(processor.submit(task, wallpaper));
    QTRY_COMPARE_WITH_TIMEOUT(results.count(), 1, kResultTimeout);
    const BlurResult fine = resultAt(results, 0);
    QVERIFY2(fine.success(), qPrintable(fine.error));
    QCOMPARE(fine.image.size(), QSize(10, 10));
    QCOMPARE(fine.image.devicePixelRatio(), 1.0);
    QCOMPARE(fine.image.pixelColor(2, 5), QColor(Qt::black));
    QCOMPARE(fine.image.pixelColor(8, 5), QColor(0, 128, 0));
}

QTEST_MAIN(TestBackgroundProcessor)

#include "test-background-processor.moc"
