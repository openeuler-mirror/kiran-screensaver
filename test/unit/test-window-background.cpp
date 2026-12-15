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

#include "animation-define.h"
#include "static-background.h"
#include "window.h"

#include <QAbstractAnimation>
#include <QAbstractEventDispatcher>
#include <QApplication>
#include <QColor>
#include <QElapsedTimer>
#include <QEvent>
#include <QImage>
#include <QList>
#include <QPainter>
#include <QPixmap>
#include <QPropertyAnimation>
#include <QScreen>
#include <QTest>
#include <QVariantAnimation>
#include <QtMath>

QT_BEGIN_NAMESPACE
// 与生产静态背景使用同一 Qt 模糊实现，测试参考图据此生成
Q_WIDGETS_EXPORT void qt_blurImage(QPainter *p, QImage &blurImage, qreal radius, bool quality, bool alphaOnly, int transposed = 0);
QT_END_NAMESPACE

using namespace Kiran::ScreenSaver;

namespace
{
// 与 Window 保持一致的静态视觉参数；测试只冻结现有设计，不重新定义产品值
const int kStaticBlurRadius = 35;
const qreal kStaticBlurAnimationEndValue = 0.9;

const QSize kWindowSize(320, 240);
const QSize kResizedWindowSize(160, 120);
// 模糊半径较大，采样时避开边缘，避免把透明/扩散区计入比较
const int kBlurCompareInset = 60;
const int kSharpCompareInset = 4;

BackgroundData makeFixedBackground(const QImage &image)
{
    BackgroundData data;
    data.mode = BackgroundMode::FixedImage;
    data.rendered = image;
    return data;
}

QImage makeColorGrid(const QSize &size)
{
    const QList<QColor> palette = {
        QColor(230, 30, 30), QColor(30, 200, 60), QColor(40, 60, 220),
        QColor(240, 220, 40), QColor(200, 40, 200), QColor(30, 200, 200),
        QColor(250, 250, 250), QColor(15, 15, 15)};

    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::black);

    QPainter painter(&image);
    painter.setPen(Qt::NoPen);
    painter.setRenderHint(QPainter::Antialiasing, false);

    const int columns = 8;
    const int rows = 6;
    for (int row = 0; row < rows; ++row)
    {
        for (int column = 0; column < columns; ++column)
        {
            const QRect cell(column * size.width() / columns, row * size.height() / rows,
                             size.width() / columns, size.height() / rows);
            // 行列使用互质步长，避免颜色只随列变化退化成竖条纹
            painter.fillRect(cell, palette.at((row * 5 + column * 3) % palette.size()));
        }
    }
    painter.end();
    return image;
}

// 深色底 + 四角异色角标 + 中心白块/十字线，用于识别裁切方向与拉伸
QImage makeLandmarkImage(const QSize &size)
{
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(QColor(18, 18, 18));

    QPainter painter(&image);
    painter.setPen(Qt::NoPen);
    painter.setRenderHint(QPainter::Antialiasing, false);

    const int markerSize = 12;
    painter.fillRect(QRect(0, 0, markerSize, markerSize), QColor(220, 20, 20));
    painter.fillRect(QRect(size.width() - markerSize, 0, markerSize, markerSize), QColor(20, 200, 40));
    painter.fillRect(QRect(0, size.height() - markerSize, markerSize, markerSize), QColor(30, 50, 220));
    painter.fillRect(QRect(size.width() - markerSize, size.height() - markerSize, markerSize, markerSize),
                     QColor(230, 210, 20));

    painter.fillRect(QRect(size.width() / 2 - 2, 0, 4, size.height()), QColor(30, 200, 200));
    painter.fillRect(QRect(0, size.height() / 2 - 2, size.width(), 4), QColor(200, 40, 200));

    const int centerSize = 16;
    painter.fillRect(QRect(size.width() / 2 - centerSize / 2, size.height() / 2 - centerSize / 2,
                           centerSize, centerSize),
                     QColor(235, 235, 235));
    painter.end();
    return image;
}

// 按 cover 语义缩放并居中裁切，参考图与生产 adjustBackground + paintEvent 同流程
QImage coverVisibleReference(const QImage &source, const QSize &targetLogicalSize, qreal dpr = 1.0)
{
    if (source.isNull() || !targetLogicalSize.isValid() || dpr <= 0)
        return QImage();

    const QSize targetPixels(qCeil(targetLogicalSize.width() * dpr),
                             qCeil(targetLogicalSize.height() * dpr));
    const QSize sourcePixels = source.size();
    if (!targetPixels.isValid() || !sourcePixels.isValid())
        return QImage();

    const qreal factor = qMax(targetPixels.width() / (double)sourcePixels.width(),
                              targetPixels.height() / (double)sourcePixels.height());
    QSize scaledSize(qFloor(sourcePixels.width() * factor + 0.5),
                     qFloor(sourcePixels.height() * factor + 0.5));
    scaledSize.setWidth(qMax(scaledSize.width(), targetPixels.width()));
    scaledSize.setHeight(qMax(scaledSize.height(), targetPixels.height()));

    QImage scaled = source.scaled(scaledSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    if (scaled.isNull())
        return QImage();
    scaled.setDevicePixelRatio(dpr);

    QImage canvas(targetPixels, QImage::Format_ARGB32_Premultiplied);
    canvas.fill(Qt::black);
    canvas.setDevicePixelRatio(dpr);

    QPainter painter(&canvas);
    painter.setRenderHints(QPainter::SmoothPixmapTransform | QPainter::Antialiasing);
    const QSizeF imageLogicalSize(scaled.width() / dpr, scaled.height() / dpr);
    const QSizeF targetLogicalSizeF(targetPixels.width() / dpr, targetPixels.height() / dpr);
    painter.drawImage(QPointF((imageLogicalSize.width() - targetLogicalSizeF.width()) / -2.0,
                              (imageLogicalSize.height() - targetLogicalSizeF.height()) / -2.0),
                      scaled);
    painter.end();
    return canvas;
}

// 拉伸参考图：若生产误用 IgnoreAspectRatio 填满窗口，会与该参考一致
QImage stretchedReference(const QImage &source, const QSize &targetLogicalSize, qreal dpr = 1.0)
{
    const QSize targetPixels(qCeil(targetLogicalSize.width() * dpr),
                             qCeil(targetLogicalSize.height() * dpr));
    QImage stretched(targetPixels, QImage::Format_ARGB32_Premultiplied);
    stretched.fill(Qt::black);
    stretched.setDevicePixelRatio(dpr);

    QPainter painter(&stretched);
    painter.setRenderHints(QPainter::SmoothPixmapTransform | QPainter::Antialiasing);
    painter.drawImage(QRect(QPoint(), targetLogicalSize), source);
    painter.end();
    return stretched;
}

QImage blurReference(const QImage &scaled)
{
    QImage blurSource = scaled.copy();
    QImage blurImage(scaled.size(), QImage::Format_ARGB32_Premultiplied);
    blurImage.fill(Qt::transparent);

    QPainter painter(&blurImage);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    qt_blurImage(&painter, blurSource, kStaticBlurRadius, true, false);
    painter.end();

    blurImage.setDevicePixelRatio(scaled.devicePixelRatio());
    return blurImage;
}

BackgroundData makeStaticBackground(const QImage &wallpaper, const QSize &targetSize)
{
    BackgroundData data;
    data.mode = BackgroundMode::BlurTransition;
    data.source = wallpaper;
    data.targetLogicalSize = targetSize;
    if (!wallpaper.isNull() && targetSize.isValid())
        data.rendered = blurReference(coverVisibleReference(wallpaper, targetSize, 1.0));
    return data;
}

// 与 Window::paintEvent 相同的合成顺序：不透明静态底图 + 按透明度叠加静态模糊层
QImage compositeReference(const QImage &sharp, const QImage &blurred, qreal opacity)
{
    QImage composed(sharp.size(), QImage::Format_ARGB32_Premultiplied);
    composed.fill(Qt::black);

    QPainter painter(&composed);
    painter.setRenderHints(QPainter::SmoothPixmapTransform | QPainter::Antialiasing);
    painter.drawImage(0, 0, sharp);
    painter.setOpacity(opacity);
    painter.drawImage(0, 0, blurred);
    painter.end();

    return composed.convertToFormat(QImage::Format_ARGB32);
}

void waitForBackgroundFade(QWidget &widget)
{
    for (QVariantAnimation *animation : widget.findChildren<QVariantAnimation *>())
    {
        QElapsedTimer timer;
        timer.start();
        while (animation->state() != QAbstractAnimation::Stopped &&
               timer.elapsed() < 3000)
        {
            QTest::qWait(10);
        }
    }
    QCoreApplication::processEvents();
}

QImage grabWidgetImmediate(QWidget &widget)
{
    QCoreApplication::processEvents();
    return widget.grab().toImage().convertToFormat(QImage::Format_ARGB32);
}

QImage grabWidget(QWidget &widget)
{
    waitForBackgroundFade(widget);
    return grabWidgetImmediate(widget);
}

struct ImageDiff
{
    bool valid = false;
    int maxChannelDiff = 0;
    double meanChannelDiff = 0;
    int comparedPixels = 0;
};

// 空图、尺寸不一致或采样区为空时 valid=false，调用方必须按失败处理，不能当作“完全一致”
ImageDiff imageDiff(const QImage &actual, const QImage &expected, int inset)
{
    ImageDiff diff;
    if (actual.isNull() || expected.isNull() || actual.size() != expected.size())
        return diff;

    const int left = inset;
    const int top = inset;
    const int right = actual.width() - inset;
    const int bottom = actual.height() - inset;
    if (right <= left || bottom <= top)
        return diff;

    qint64 channelSum = 0;
    for (int y = top; y < bottom; ++y)
    {
        for (int x = left; x < right; ++x)
        {
            const QColor actualColor = actual.pixelColor(x, y);
            const QColor expectedColor = expected.pixelColor(x, y);
            const int channelDiff = qMax(qMax(qAbs(actualColor.red() - expectedColor.red()),
                                              qAbs(actualColor.green() - expectedColor.green())),
                                         qAbs(actualColor.blue() - expectedColor.blue()));
            diff.maxChannelDiff = qMax(diff.maxChannelDiff, channelDiff);
            channelSum += channelDiff;
            ++diff.comparedPixels;
        }
    }

    if (diff.comparedPixels > 0)
    {
        diff.meanChannelDiff = double(channelSum) / diff.comparedPixels;
        diff.valid = true;
    }
    return diff;
}

bool colorNear(const QColor &actual, const QColor &expected, int tolerance)
{
    return qAbs(actual.red() - expected.red()) <= tolerance &&
           qAbs(actual.green() - expected.green()) <= tolerance &&
           qAbs(actual.blue() - expected.blue()) <= tolerance;
}

// cover 模式下图源必须填满窗口四边；黑边即 letterbox，说明缩放/定位未覆盖
bool edgesFilledWithContent(const QImage &image, int minBrightness = 8)
{
    if (image.isNull())
        return false;

    for (int x = 0; x < image.width(); ++x)
    {
        const QColor top = image.pixelColor(x, 0);
        const QColor bottom = image.pixelColor(x, image.height() - 1);
        if (qMax(qMax(top.red(), top.green()), top.blue()) < minBrightness ||
            qMax(qMax(bottom.red(), bottom.green()), bottom.blue()) < minBrightness)
        {
            return false;
        }
    }

    for (int y = 0; y < image.height(); ++y)
    {
        const QColor left = image.pixelColor(0, y);
        const QColor right = image.pixelColor(image.width() - 1, y);
        if (qMax(qMax(left.red(), left.green()), left.blue()) < minBrightness ||
            qMax(qMax(right.red(), right.green()), right.blue()) < minBrightness)
        {
            return false;
        }
    }
    return true;
}

// startTimer 使用 ID 定时器，QObject 子对象里看不到；只能查事件分发器的注册表
bool hasRegisteredTimerWithInterval(const QObject *object, int interval)
{
    QAbstractEventDispatcher *dispatcher = QAbstractEventDispatcher::instance();
    if (!dispatcher)
        return false;

    const QList<QAbstractEventDispatcher::TimerInfo> timers =
        dispatcher->registeredTimers(const_cast<QObject *>(object));
    for (const QAbstractEventDispatcher::TimerInfo &timer : timers)
    {
        if (timer.interval == interval)
            return true;
    }
    return false;
}

void showWindow(Window &window, const QSize &size)
{
    window.resize(size);
    window.show();
    QTest::qWait(20);
}

// 统计可见窗口的 Paint 事件，用于证明 setBackground 主动触发了重绘
class PaintCounter : public QObject
{
public:
    int paintCount() const { return m_paintCount; }
    void reset() { m_paintCount = 0; }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::Paint)
            ++m_paintCount;
        return QObject::eventFilter(watched, event);
    }

private:
    int m_paintCount = 0;
};

#define QVERIFY_IMAGE_CLOSE(actualExpression, expectedExpression, insetValue, meanLimit, maxLimit)     \
    do                                                                                                 \
    {                                                                                                  \
        const QImage actualImage_ = (actualExpression);                                                \
        const QImage expectedImage_ = (expectedExpression);                                            \
        QVERIFY2(!actualImage_.isNull(), "actual image is null");                                      \
        QVERIFY2(!expectedImage_.isNull(), "expected image is null");                                  \
        QCOMPARE(actualImage_.size(), expectedImage_.size());                                          \
        const ImageDiff imageDiff_ = imageDiff(actualImage_, expectedImage_, (insetValue));            \
        QVERIFY2(imageDiff_.valid, "image diff invalid: size mismatch or empty sample region");        \
        QVERIFY2(imageDiff_.meanChannelDiff <= (meanLimit) && imageDiff_.maxChannelDiff <= (maxLimit), \
                 qPrintable(QString("image mismatch: mean=%1 max=%2")                                  \
                                .arg(imageDiff_.meanChannelDiff)                                       \
                                .arg(imageDiff_.maxChannelDiff)));                                     \
    } while (false)

#define QVERIFY_IMAGE_DIFFERS(actualExpression, expectedExpression, insetValue, minMeanDiff)    \
    do                                                                                          \
    {                                                                                           \
        const QImage actualImage_ = (actualExpression);                                         \
        const QImage expectedImage_ = (expectedExpression);                                     \
        QVERIFY2(!actualImage_.isNull(), "actual image is null");                               \
        QVERIFY2(!expectedImage_.isNull(), "expected image is null");                           \
        QCOMPARE(actualImage_.size(), expectedImage_.size());                                   \
        const ImageDiff imageDiff_ = imageDiff(actualImage_, expectedImage_, (insetValue));     \
        QVERIFY2(imageDiff_.valid, "image diff invalid: size mismatch or empty sample region"); \
        QVERIFY2(imageDiff_.meanChannelDiff > (minMeanDiff),                                    \
                 qPrintable(QString("images unexpectedly similar: mean=%1")                     \
                                .arg(imageDiff_.meanChannelDiff)));                             \
    } while (false)
}  // namespace

class TestWindowBackground : public QObject
{
    Q_OBJECT
private slots:
    void testFixedImageIgnoresBlurTransition();
    void testResizeDoesNotReBlurFixedImage();
    void testCoverCropsNonMatchingAspectRatio();
    void testFallbackRestoresBlurRequest();
    void testFallbackUsesLatestStaticImage();
    void testMissingStaticBackgroundPaintsOpaqueColor();
    void testEmptyFixedBackgroundKeepsCurrentDisplay();
    void testSetBackgroundRepaintsVisibleWindow();
    void testFixedImageFillModeChange();
    void testExtremeWallpaperUsesVisibleCover();
    void testStaticRefinementPreservesAnimation();
    void testStaticTransitionRegression_data();
    void testStaticTransitionRegression();
    void testStaticBlurAfterUnblurredResize();
    void testSameStaticBackgroundKeepsBlurState();
    void testAnimationStoppedOnFixedImage();
    void testFixedImageUsesScreenDevicePixelRatio();
    void testStaticLayerAlignmentAndLateDelivery();
    void testStaticWithoutRenderedLayerStaysSharp();
    void testLateStaticLayerAtSameSize();
    void testDynamicRevealCrossfades();
    void testImmediateFixedReplacementSkipsBlackFade();
    void testImmediateFixedReplacementPreservesActiveFade_data();
    void testImmediateFixedReplacementPreservesActiveFade();
    void testImmediateInitialFixedShowsOnFirstPaint();
    void testDynamicRevealDisabledByAnimation();
    void testDynamicRevealResizeAborts();
    void testLowResolutionFixedImageFillsWindow();
};

void TestWindowBackground::testFixedImageIgnoresBlurTransition()
{
    const QImage fixed = makeColorGrid(kWindowSize);
    const QImage fixedReference = coverVisibleReference(fixed, kWindowSize);

    Window window(false, QGuiApplication::primaryScreen());
    showWindow(window, kWindowSize);
    window.applyBackground(makeFixedBackground(fixed));
    QCOMPARE(window.backgroundMode(), BackgroundMode::FixedImage);
    QVERIFY_IMAGE_CLOSE(grabWidget(window), fixedReference, kSharpCompareInset, 2.0, 8);

    const QImage beforeRequest = grabWidget(window);

    window.setBlurBackground(true);
    QVERIFY(window.getBlurBackground());
    QVERIFY_IMAGE_CLOSE(grabWidget(window), beforeRequest, kSharpCompareInset, 1.0, 4);

    window.setBlurBackground(false);
    QVERIFY(!window.getBlurBackground());
    QVERIFY_IMAGE_CLOSE(grabWidget(window), beforeRequest, kSharpCompareInset, 1.0, 4);

    // 固定图期间静态更新的过滤由 Coordinator 单测与集成测试覆盖。

    // 开启动画时同样只记录请求，不启动会改写固定图的动画
    Window animated(true, QGuiApplication::primaryScreen());
    showWindow(animated, kWindowSize);
    animated.applyBackground(makeFixedBackground(fixed));
    const QImage animatedBefore = grabWidget(animated);
    animated.setBlurBackground(true);
    QVERIFY(animated.getBlurBackground());
    QTest::qWait(500);
    QVERIFY_IMAGE_CLOSE(grabWidget(animated), animatedBefore, kSharpCompareInset, 1.0, 4);
}

void TestWindowBackground::testResizeDoesNotReBlurFixedImage()
{
    const QImage fixed = makeColorGrid(kWindowSize);

    Window window(false, QGuiApplication::primaryScreen());
    showWindow(window, kWindowSize);
    window.applyBackground(makeFixedBackground(fixed));

    // show 后尺寸未变时 setFixedBackground 的目标也是当前窗口尺寸，先强制一次真实 resize
    window.resize(kResizedWindowSize);
    QTest::qWait(30);

    const QImage resized = grabWidget(window);
    QCOMPARE(resized.size(), kResizedWindowSize);

    const QImage expected = coverVisibleReference(fixed, kResizedWindowSize);
    QVERIFY_IMAGE_CLOSE(resized, expected, kSharpCompareInset, 2.0, 10);

    // 二次模糊会把高对比色块抹平，必须与模糊参考明显不同
    QVERIFY_IMAGE_DIFFERS(resized, blurReference(expected), kSharpCompareInset, 5.0);
}

void TestWindowBackground::testCoverCropsNonMatchingAspectRatio()
{
    // 16:9 源图放入 4:3 窗口：保持高度，左右居中裁切，不能横向拉伸
    {
        const QImage wide = makeLandmarkImage(QSize(320, 180));
        const QSize windowSize(160, 120);
        Window window(false, QGuiApplication::primaryScreen());
        showWindow(window, windowSize);
        window.applyBackground(makeFixedBackground(wide));

        const QImage actual = grabWidget(window);
        QCOMPARE(actual.size(), windowSize);
        QVERIFY_IMAGE_CLOSE(actual, coverVisibleReference(wide, windowSize), 3, 3.0, 12);
        // 拉伸参考图与正确裁切图的差异集中在角标区，整体均值较小；
        // 是否真的裁切由下方边缘采样做强断言
        QVERIFY_IMAGE_DIFFERS(actual, stretchedReference(wide, windowSize), 3, 1.0);
        QVERIFY2(edgesFilledWithContent(actual), "wide-to-4:3 cover left black letterbox edges");

        // 左右角标被裁掉，边缘露出深色背景；拉伸参考图在同一位置会是角标颜色
        QVERIFY2(colorNear(actual.pixelColor(2, 10), QColor(18, 18, 18), 14),
                 qPrintable(QString("left crop edge is not background: %1").arg(actual.pixelColor(2, 10).name())));
        QVERIFY2(colorNear(actual.pixelColor(windowSize.width() - 3, 10), QColor(18, 18, 18), 14),
                 qPrintable(QString("right crop edge is not background: %1")
                                .arg(actual.pixelColor(windowSize.width() - 3, 10).name())));
        QVERIFY(colorNear(actual.pixelColor(80, 60), QColor(235, 235, 235), 24));
    }

    // 4:3 源图放入 16:9 窗口：保持宽度，上下居中裁切
    {
        const QImage tall = makeLandmarkImage(QSize(160, 120));
        const QSize windowSize(320, 180);
        Window window(false, QGuiApplication::primaryScreen());
        showWindow(window, windowSize);
        window.applyBackground(makeFixedBackground(tall));

        const QImage actual = grabWidget(window);
        QCOMPARE(actual.size(), windowSize);
        QVERIFY_IMAGE_CLOSE(actual, coverVisibleReference(tall, windowSize), 3, 3.0, 12);
        QVERIFY_IMAGE_DIFFERS(actual, stretchedReference(tall, windowSize), 3, 1.0);
        QVERIFY2(edgesFilledWithContent(actual), "4:3-to-wide cover left black letterbox edges");

        // 上下角标被裁掉，顶部边缘露出深色背景；拉伸参考图在同一位置会是角标颜色
        QVERIFY2(colorNear(actual.pixelColor(10, 2), QColor(18, 18, 18), 14),
                 qPrintable(QString("top crop edge is not background: %1").arg(actual.pixelColor(10, 2).name())));
        QVERIFY2(colorNear(actual.pixelColor(windowSize.width() - 10, 2), QColor(18, 18, 18), 14),
                 qPrintable(QString("top right crop edge is not background: %1")
                                .arg(actual.pixelColor(windowSize.width() - 10, 2).name())));
        QVERIFY(colorNear(actual.pixelColor(160, 90), QColor(235, 235, 235), 24));
    }
}

void TestWindowBackground::testFallbackRestoresBlurRequest()
{
    const QImage wallpaper = makeColorGrid(kWindowSize);
    const QImage fixed = makeColorGrid(QSize(800, 600)).mirrored(true, false);
    const QImage sharp = coverVisibleReference(wallpaper, kWindowSize);
    const QImage blurred = blurReference(sharp);

    Window window(false, QGuiApplication::primaryScreen());
    showWindow(window, kWindowSize);
    window.applyBackground(makeStaticBackground(wallpaper, window.size()));
    QVERIFY_IMAGE_CLOSE(grabWidget(window), sharp, kBlurCompareInset, 2.0, 8);

    window.setBlurBackground(true);
    QCOMPARE(window.blurOpacity(), 1.0);
    QVERIFY_IMAGE_CLOSE(grabWidget(window), blurred, kBlurCompareInset, 2.0, 12);

    window.applyBackground(makeFixedBackground(fixed));
    QCOMPARE(window.backgroundMode(), BackgroundMode::FixedImage);
    QVERIFY(window.getBlurBackground());

    window.applyBackground(makeStaticBackground(wallpaper, window.size()));
    QCOMPARE(window.backgroundMode(), BackgroundMode::BlurTransition);
    QVERIFY(window.getBlurBackground());
    QCOMPARE(window.blurOpacity(), 1.0);
    QVERIFY_IMAGE_CLOSE(grabWidget(window), blurred, kBlurCompareInset, 2.0, 12);

    window.setBlurBackground(false);
    QCOMPARE(window.blurOpacity(), 0.0);
    QVERIFY_IMAGE_CLOSE(grabWidget(window), sharp, kBlurCompareInset, 2.0, 8);

    // 开启动画：固定图期间请求 true，回退须立即恢复到原动画终值，而不是重新淡入
    Window animated(true, QGuiApplication::primaryScreen());
    showWindow(animated, kWindowSize);
    animated.applyBackground(BackgroundData(BackgroundMode::BlurTransition, wallpaper, blurred, animated.size()));
    QTest::qWait(20);
    animated.setBlurBackground(true);
    QTest::qWait(20);
    animated.applyBackground(makeFixedBackground(fixed));
    animated.applyBackground(BackgroundData(BackgroundMode::BlurTransition, wallpaper, blurred, animated.size()));
    QVERIFY(animated.getBlurBackground());
    QVERIFY(qAbs(animated.blurOpacity() - kStaticBlurAnimationEndValue) < 0.001);
    QVERIFY_IMAGE_CLOSE(grabWidget(animated),
                        compositeReference(sharp, blurred, kStaticBlurAnimationEndValue),
                        kBlurCompareInset, 3.0, 14);

    animated.setBlurBackground(false);
    animated.applyBackground(makeFixedBackground(fixed));
    animated.applyBackground(BackgroundData(BackgroundMode::BlurTransition, wallpaper, blurred, animated.size()));
    QVERIFY(!animated.getBlurBackground());
    QCOMPARE(animated.blurOpacity(), 0.0);
    QVERIFY_IMAGE_CLOSE(grabWidget(animated), sharp, kBlurCompareInset, 2.0, 8);
}

void TestWindowBackground::testFallbackUsesLatestStaticImage()
{
    const QImage wallpaperA = makeColorGrid(kWindowSize);
    QImage wallpaperC = makeColorGrid(kWindowSize);
    wallpaperC.invertPixels();
    const QImage fixedB = makeColorGrid(QSize(640, 480));

    Window window(false, QGuiApplication::primaryScreen());
    showWindow(window, kWindowSize);
    window.applyBackground(makeStaticBackground(wallpaperA, window.size()));
    QTest::qWait(20);

    const QImage referenceA = coverVisibleReference(wallpaperA, kWindowSize);
    const QImage referenceB = coverVisibleReference(fixedB, kWindowSize);
    const QImage referenceC = coverVisibleReference(wallpaperC, kWindowSize);

    window.applyBackground(makeFixedBackground(fixedB));
    QVERIFY_IMAGE_CLOSE(grabWidget(window), referenceB, kSharpCompareInset, 2.0, 10);

    window.applyBackground(makeStaticBackground(wallpaperC, window.size()));
    const QImage fallbackImage = grabWidget(window);
    QVERIFY_IMAGE_CLOSE(fallbackImage, referenceC, kSharpCompareInset, 2.0, 8);
    QVERIFY_IMAGE_DIFFERS(fallbackImage, referenceA, kSharpCompareInset, 10.0);
    QVERIFY_IMAGE_DIFFERS(fallbackImage, referenceB, kSharpCompareInset, 10.0);
}

void TestWindowBackground::testMissingStaticBackgroundPaintsOpaqueColor()
{
    // 空图：窗口必须绘制完整不透明黑色，且不能残留旧图
    Window window(false, QGuiApplication::primaryScreen());
    showWindow(window, QSize(64, 48));
    window.applyBackground(makeStaticBackground(makeColorGrid(QSize(64, 48)), window.size()));
    QTest::qWait(20);
    window.applyBackground(makeStaticBackground(QImage(), window.size()));

    const QImage black = grabWidget(window);
    QCOMPARE(black.size(), QSize(64, 48));
    for (int y = 0; y < black.height(); ++y)
    {
        for (int x = 0; x < black.width(); ++x)
        {
            const QColor color = black.pixelColor(x, y);
            QCOMPARE(color.red(), 0);
            QCOMPARE(color.green(), 0);
            QCOMPARE(color.blue(), 0);
            QCOMPARE(color.alpha(), 255);
        }
    }

    // 无绑定屏幕时也必须按当前尺寸安全缩放，空图回落为不透明黑色
    Window screenless(false, nullptr);
    showWindow(screenless, QSize(64, 48));
    screenless.applyBackground(makeStaticBackground(makeColorGrid(QSize(64, 48)), screenless.size()));
    QTest::qWait(20);
    screenless.applyBackground(makeStaticBackground(QImage(), screenless.size()));

    const QImage screenlessBlack = grabWidget(screenless);
    QCOMPARE(screenlessBlack.size(), QSize(64, 48));
    for (int y = 0; y < screenlessBlack.height(); ++y)
    {
        for (int x = 0; x < screenlessBlack.width(); ++x)
        {
            const QColor color = screenlessBlack.pixelColor(x, y);
            QCOMPARE(color.alpha(), 255);
            QCOMPARE(color.rgb() & 0x00ffffffu, 0u);
        }
    }
}

void TestWindowBackground::testEmptyFixedBackgroundKeepsCurrentDisplay()
{
    const QImage wallpaper = makeColorGrid(kWindowSize);
    const QImage fixed = makeColorGrid(kWindowSize).mirrored(true, true);

    Window window(false, QGuiApplication::primaryScreen());
    showWindow(window, kWindowSize);
    window.applyBackground(makeStaticBackground(wallpaper, window.size()));
    QTest::qWait(20);
    const QImage staticPixels = grabWidget(window);

    // 静态策略下传入空固定图应保持静态显示，不切换到黑屏
    window.applyBackground(makeFixedBackground(QImage()));
    QCOMPARE(window.backgroundMode(), BackgroundMode::BlurTransition);
    QVERIFY_IMAGE_CLOSE(grabWidget(window), staticPixels, kSharpCompareInset, 1.0, 4);

    // 固定策略下传入空图同样保持当前固定图，由 ScreenManager 只在成功结果后调用
    window.applyBackground(makeFixedBackground(fixed));
    QCOMPARE(window.backgroundMode(), BackgroundMode::FixedImage);
    const QImage fixedPixels = grabWidget(window);
    window.applyBackground(makeFixedBackground(QImage()));
    QCOMPARE(window.backgroundMode(), BackgroundMode::FixedImage);
    QVERIFY_IMAGE_CLOSE(grabWidget(window), fixedPixels, kSharpCompareInset, 1.0, 4);
}

void TestWindowBackground::testSetBackgroundRepaintsVisibleWindow()
{
    const QImage wallpaperA = makeColorGrid(kWindowSize);
    const QImage wallpaperB = makeColorGrid(kWindowSize).mirrored(true, true);

    Window window(false, QGuiApplication::primaryScreen());
    showWindow(window, kWindowSize);
    window.applyBackground(makeStaticBackground(wallpaperA, window.size()));
    QTest::qWait(30);

    PaintCounter counter;
    window.installEventFilter(&counter);
    grabWidget(window);
    counter.reset();

    // 不调用 grab()，只依赖 setBackground 自身的 update() 触发重绘
    window.applyBackground(makeStaticBackground(wallpaperB, window.size()));
    QTest::qWait(50);
    window.removeEventFilter(&counter);
    QVERIFY2(counter.paintCount() > 0, "setBackground did not schedule a repaint on a visible window");

    const QImage repainted = grabWidget(window);
    QVERIFY_IMAGE_CLOSE(repainted, coverVisibleReference(wallpaperB, kWindowSize), kSharpCompareInset, 2.0, 8);
    QVERIFY_IMAGE_DIFFERS(repainted, coverVisibleReference(wallpaperA, kWindowSize), kSharpCompareInset, 10.0);
}

void TestWindowBackground::testFixedImageFillModeChange()
{
    const QImage image = makeColorGrid(QSize(640, 240));
    Window window(false, QGuiApplication::primaryScreen());
    showWindow(window, kWindowSize);
    BackgroundData data = makeFixedBackground(image);
    window.applyBackground(data);
    QVERIFY_IMAGE_CLOSE(grabWidget(window), coverVisibleReference(image, kWindowSize),
                        kSharpCompareInset, 2.0, 8);

    // 图像与目标尺寸不变时，切换铺满方式也必须刷新缓存。
    data.fillWindow = true;
    window.applyBackground(data);
    QVERIFY_IMAGE_CLOSE(grabWidget(window), stretchedReference(image, kWindowSize),
                        kSharpCompareInset, 2.0, 8);
}

void TestWindowBackground::testExtremeWallpaperUsesVisibleCover()
{
#if QT_VERSION >= QT_VERSION_CHECK(5, 12, 0)
    QImage wallpaper(1, 600, QImage::Format_RGBA64);
#else
    QImage wallpaper(1, 600, QImage::Format_ARGB32_Premultiplied);
#endif
    wallpaper.fill(QColor(30, 120, 80));
    const QImage cover = coverScale(wallpaper, kWindowSize, 1.0);
    QCOMPARE(cover.size(), kWindowSize);
    QCOMPARE(cover.pixelColor(0, 0), QColor(30, 120, 80));
    QCOMPARE(cover.pixelColor(cover.width() - 1, cover.height() - 1), QColor(30, 120, 80));
}

void TestWindowBackground::testStaticRefinementPreservesAnimation()
{
    Window window(true, QGuiApplication::primaryScreen());
    showWindow(window, kWindowSize);
    const QImage wallpaper = makeColorGrid(kWindowSize);
    const QImage fine = blurReference(wallpaper);
    const QImage coarse = fine.scaled(kWindowSize / 16, Qt::IgnoreAspectRatio);
    BackgroundData data(BackgroundMode::BlurTransition, wallpaper, coarse, kWindowSize);
    window.applyBackground(data);
    window.setBlurBackground(true);
    QVERIFY(hasRegisteredTimerWithInterval(&window, BACKGROUND_BLUR_ANIMATION_DELAY_MS));

    data.rendered = fine;
    window.applyBackground(data);
    QVERIFY(hasRegisteredTimerWithInterval(&window, BACKGROUND_BLUR_ANIMATION_DELAY_MS));
    QCOMPARE(window.blurOpacity(), 0.0);

    auto* animation = window.findChild<QPropertyAnimation*>();
    QVERIFY(animation != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(animation->state(), QAbstractAnimation::Running, 3000);
    animation->setCurrentTime(BACKGROUND_BLUR_ANIMATION_DURATION_MS / 2);
    const qreal opacity = window.blurOpacity();
    QVERIFY(opacity > 0.0 && opacity < kStaticBlurAnimationEndValue);
    data.rendered = coarse;
    window.applyBackground(data);
    data.rendered = fine;
    window.applyBackground(data);
    QCOMPARE(window.blurOpacity(), opacity);
    QCOMPARE(animation->currentTime(), BACKGROUND_BLUR_ANIMATION_DURATION_MS / 2);
    QCOMPARE(animation->state(), QAbstractAnimation::Running);
}

void TestWindowBackground::testStaticTransitionRegression_data()
{
    QTest::addColumn<QSize>("wallpaperSize");
    QTest::addColumn<QSize>("coverSize");

    QTest::newRow("same-aspect") << kWindowSize << kWindowSize;
    QTest::newRow("wide-wallpaper") << QSize(600, 300) << QSize(480, 240);
    QTest::newRow("tall-wallpaper") << QSize(300, 600) << QSize(320, 640);
}

void TestWindowBackground::testStaticTransitionRegression()
{
    QFETCH(QSize, wallpaperSize);
    QFETCH(QSize, coverSize);

    const QImage wallpaper = makeColorGrid(wallpaperSize);
    const QImage sharp = coverVisibleReference(wallpaper, kWindowSize);
    const QImage blurredCover = blurReference(wallpaper.scaled(
        coverSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
    // 参考图先模糊整张铺满图，再取居中可见区域。
    const QPoint visibleOrigin((coverSize.width() - kWindowSize.width()) / 2,
                               (coverSize.height() - kWindowSize.height()) / 2);
    const QImage blurred = blurredCover.copy(QRect(visibleOrigin, kWindowSize));

    // 非动画路径：请求 true→1.0，false→0.0
    Window plain(false, QGuiApplication::primaryScreen());
    showWindow(plain, kWindowSize);
    plain.applyBackground(BackgroundData(BackgroundMode::BlurTransition, wallpaper, blurred, plain.size()));
    QTest::qWait(20);

    plain.setBlurBackground(true);
    QCOMPARE(plain.blurOpacity(), 1.0);
    QVERIFY_IMAGE_CLOSE(grabWidget(plain), blurred, kBlurCompareInset, 2.0, 12);

    plain.setBlurBackground(false);
    QCOMPARE(plain.blurOpacity(), 0.0);
    QVERIFY_IMAGE_CLOSE(grabWidget(plain), sharp, kBlurCompareInset, 2.0, 8);

    // 动画路径：延迟 400ms + 400ms 后稳定在 0.9，反向结束后稳定在 0
    Window animated(true, QGuiApplication::primaryScreen());
    showWindow(animated, kWindowSize);
    animated.applyBackground(BackgroundData(BackgroundMode::BlurTransition, wallpaper, blurred, animated.size()));
    QTest::qWait(20);
    animated.setBlurBackground(true);
    QTRY_VERIFY_WITH_TIMEOUT(
        qAbs(animated.blurOpacity() - kStaticBlurAnimationEndValue) < 0.001, 3000);

    QVERIFY_IMAGE_CLOSE(grabWidget(animated),
                        compositeReference(sharp, blurred, kStaticBlurAnimationEndValue),
                        kBlurCompareInset, 3.0, 14);

    animated.setBlurBackground(false);
    QTRY_VERIFY_WITH_TIMEOUT(qAbs(animated.blurOpacity()) < 0.001, 2000);
    QVERIFY_IMAGE_CLOSE(grabWidget(animated), sharp, kBlurCompareInset, 2.0, 8);
}

void TestWindowBackground::testStaticBlurAfterUnblurredResize()
{
    const QSize initialSize(320, 240);
    const QSize targetSize(480, 360);
    const QImage wallpaper = makeColorGrid(QSize(640, 480));
    Window window(false, QGuiApplication::primaryScreen());
    showWindow(window, initialSize);
    window.applyBackground(makeStaticBackground(wallpaper, window.size()));

    window.resize(targetSize);
    QCoreApplication::processEvents();
    const QImage sharp = coverVisibleReference(wallpaper, targetSize);
    QVERIFY_IMAGE_CLOSE(grabWidget(window), sharp, kSharpCompareInset, 2.0, 8);

    // 新尺寸的模糊层由 Coordinator 迟到交付，Window 先保持安全底图
    window.applyBackground(makeStaticBackground(wallpaper, targetSize));
    window.setBlurBackground(true);
    QCOMPARE(window.blurOpacity(), 1.0);
    QVERIFY_IMAGE_CLOSE(grabWidget(window), blurReference(sharp),
                        kBlurCompareInset, 2.0, 12);

    window.setBlurBackground(false);
    QVERIFY_IMAGE_CLOSE(grabWidget(window), sharp, kSharpCompareInset, 2.0, 8);
}

void TestWindowBackground::testSameStaticBackgroundKeepsBlurState()
{
    const BackgroundData background = makeStaticBackground(makeColorGrid(kWindowSize), kWindowSize);
    Window window(true, QGuiApplication::primaryScreen());
    showWindow(window, kWindowSize);
    window.applyBackground(background);
    window.setBlurBackground(true);
    window.setBlurOpacity(0.4);
    const QImage before = grabWidget(window);

    // 等待/失败屏收到相同静态壁纸时，既不重置当前过渡，也不重建背景。
    window.applyBackground(background);
    QVERIFY(qAbs(window.blurOpacity() - 0.4) < 0.001);
    QVERIFY_IMAGE_CLOSE(grabWidget(window), before, kBlurCompareInset, 1.0, 4);
}

void TestWindowBackground::testAnimationStoppedOnFixedImage()
{
    const QImage wallpaper = makeColorGrid(kWindowSize);
    const QImage fixed = makeColorGrid(kWindowSize).mirrored(false, true);
    const QImage fixedReference = coverVisibleReference(fixed, kWindowSize);

    // 延迟 timer 尚未触发时切换固定图
    Window delayed(true, QGuiApplication::primaryScreen());
    showWindow(delayed, kWindowSize);
    delayed.applyBackground(makeStaticBackground(wallpaper, delayed.size()));
    QTest::qWait(20);
    delayed.setBlurBackground(true);
    QTest::qWait(50);

    auto *delayedAnimation = delayed.findChild<QPropertyAnimation *>();
    QVERIFY(delayedAnimation != nullptr);
    QVERIFY(QAbstractEventDispatcher::instance() != nullptr);
    // 先确认检查方式有效：切换前 400ms 延迟 timer 确实处于注册状态
    QVERIFY2(hasRegisteredTimerWithInterval(&delayed, BACKGROUND_BLUR_ANIMATION_DELAY_MS),
             "blur delay timer is not registered before switching to fixed image");

    delayed.applyBackground(makeFixedBackground(fixed));
    QCOMPARE(delayedAnimation->state(), QAbstractAnimation::Stopped);

    // killTimer 缺失但 ID 已清零时动画不会启动，仅查 state 无法发现 timer 泄漏；
    // 450ms 落在 400–800ms 窗口内，state 必须 Stopped 且 400ms timer 必须已注销
    QTest::qWait(450);
    QCOMPARE(delayedAnimation->state(), QAbstractAnimation::Stopped);
    QVERIFY2(!hasRegisteredTimerWithInterval(&delayed, BACKGROUND_BLUR_ANIMATION_DELAY_MS),
             "blur delay timer is still registered 450ms after switching to fixed image");

    QTest::qWait(900);

    QCOMPARE(delayed.backgroundMode(), BackgroundMode::FixedImage);
    QVERIFY(delayed.getBlurBackground());
    QCOMPARE(delayed.blurOpacity(), 0.0);
    QCOMPARE(delayedAnimation->state(), QAbstractAnimation::Stopped);
    QVERIFY2(!hasRegisteredTimerWithInterval(&delayed, BACKGROUND_BLUR_ANIMATION_DELAY_MS),
             "blur delay timer restarted after switching to fixed image");
    QVERIFY_IMAGE_CLOSE(grabWidget(delayed), fixedReference, kSharpCompareInset, 2.0, 10);

    // 动画进行中切换固定图
    Window running(true, QGuiApplication::primaryScreen());
    showWindow(running, kWindowSize);
    running.applyBackground(makeStaticBackground(wallpaper, running.size()));
    QTest::qWait(20);
    running.setBlurBackground(true);
    auto *runningAnimation = running.findChild<QPropertyAnimation *>();
    QVERIFY(runningAnimation != nullptr);
    // 等待延迟结束并进入动画中间态，再切换固定图
    QTRY_VERIFY_WITH_TIMEOUT(running.blurOpacity() > 0.05, 3000);
    QCOMPARE(runningAnimation->state(), QAbstractAnimation::Running);

    running.applyBackground(makeFixedBackground(fixed));
    QCOMPARE(runningAnimation->state(), QAbstractAnimation::Stopped);
    QTest::qWait(600);

    QCOMPARE(running.backgroundMode(), BackgroundMode::FixedImage);
    QCOMPARE(running.blurOpacity(), 0.0);
    QCOMPARE(runningAnimation->state(), QAbstractAnimation::Stopped);
    QVERIFY_IMAGE_CLOSE(grabWidget(running), fixedReference, kSharpCompareInset, 2.0, 10);
}

void TestWindowBackground::testFixedImageUsesScreenDevicePixelRatio()
{
    QScreen *screen = QGuiApplication::primaryScreen();
    const qreal dpr = screen ? screen->devicePixelRatio() : 1.0;
    const bool expectDpr2 = qEnvironmentVariableIsSet("KIRAN_TEST_EXPECT_DPR2");

    // 专用进程必须真正运行在 DPR2，否则视为测试环境失效而不是跳过
    if (expectDpr2)
        QVERIFY2(qFuzzyCompare(dpr, 2.0), qPrintable(QString("expected DPR2 environment, got DPR=%1").arg(dpr)));
    else if (!qFuzzyCompare(dpr, 2.0))
        QSKIP("requires offscreen QT_SCALE_FACTOR=2 environment");

    // 物理 640x480 对应逻辑 320x240；固定图按屏幕 DPR 输出，保留物理像素细节
    const QImage source = makeColorGrid(QSize(640, 480));
    Window window(false, screen);
    window.resize(kWindowSize);
    window.show();
    QTest::qWait(20);
    window.applyBackground(makeFixedBackground(source));

    const QPixmap grabbed = window.grab();
    QCOMPARE(grabbed.devicePixelRatio(), 2.0);
    QCOMPARE(grabbed.size(), QSize(640, 480));
    QVERIFY_IMAGE_CLOSE(grabbed.toImage().convertToFormat(QImage::Format_ARGB32),
                        coverVisibleReference(source, kWindowSize, 2.0),
                        kSharpCompareInset, 2.0, 10);

    // 动态固定图的入场过渡也必须按屏幕 DPR 输出
    Window reveal(true, screen);
    showWindow(reveal, kWindowSize);
    reveal.applyBackground(makeStaticBackground(source, kWindowSize));
    reveal.setBlurOpacity(1.0);
    reveal.applyBackground(makeFixedBackground(source));
    QTest::qWait(BACKGROUND_FADE_IN_DURATION_MS + 150);

    const QPixmap revealGrabbed = reveal.grab();
    QCOMPARE(revealGrabbed.devicePixelRatio(), 2.0);
    QCOMPARE(revealGrabbed.size(), QSize(640, 480));
    QVERIFY_IMAGE_CLOSE(revealGrabbed.toImage().convertToFormat(QImage::Format_ARGB32),
                        coverVisibleReference(source, kWindowSize, 2.0),
                        kSharpCompareInset, 2.0, 10);
}

void TestWindowBackground::testStaticLayerAlignmentAndLateDelivery()
{
    const QSize initialSize(320, 240);
    const QSize resizedSize(480, 360);
    const QImage wallpaper = makeColorGrid(QSize(640, 480));

    BackgroundData data;
    data.mode = BackgroundMode::BlurTransition;
    data.source = wallpaper;
    data.targetLogicalSize = initialSize;
    data.rendered = blurReference(coverVisibleReference(wallpaper, initialSize));
    QVERIFY(!data.rendered.isNull());

    Window window(false, QGuiApplication::primaryScreen());
    showWindow(window, initialSize);
    window.applyBackground(data);
    window.setBlurBackground(true);
    QVERIFY_IMAGE_CLOSE(grabWidget(window),
                        blurReference(coverVisibleReference(wallpaper, initialSize)),
                        kBlurCompareInset, 2.0, 12);

    // 旧尺寸层在 resize 后不得错位叠加，只能显示安全底图
    window.resize(resizedSize);
    QCoreApplication::processEvents();
    QVERIFY_IMAGE_CLOSE(grabWidget(window),
                        coverVisibleReference(wallpaper, resizedSize),
                        kSharpCompareInset, 2.0, 8);

    // 新尺寸层迟到后必须正确叠加
    data.targetLogicalSize = resizedSize;
    const QImage resizedBlur = blurReference(coverVisibleReference(wallpaper, resizedSize));
    data.rendered = resizedBlur.scaled(resizedSize / 4, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QVERIFY(!data.rendered.isNull());
    window.applyBackground(data);
    QVERIFY_IMAGE_CLOSE(grabWidget(window),
                        data.rendered.scaled(resizedSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation),
                        kBlurCompareInset, 2.0, 12);
}

void TestWindowBackground::testStaticWithoutRenderedLayerStaysSharp()
{
    const QSize windowSize(320, 240);
    const QImage wallpaper = makeColorGrid(QSize(640, 480));

    BackgroundData data;
    data.mode = BackgroundMode::BlurTransition;
    data.source = wallpaper;
    data.targetLogicalSize = windowSize;

    Window window(false, QGuiApplication::primaryScreen());
    showWindow(window, windowSize);
    window.applyBackground(data);
    window.setBlurBackground(true);
    QCOMPARE(window.blurOpacity(), 1.0);

    // Window 不再生成模糊层；没有 rendered 时必须保持原图
    QVERIFY_IMAGE_CLOSE(grabWidget(window),
                        coverVisibleReference(wallpaper, windowSize),
                        kSharpCompareInset, 2.0, 8);
}

void TestWindowBackground::testLateStaticLayerAtSameSize()
{
    const QImage wallpaper = makeColorGrid(QSize(640, 480));

    BackgroundData data;
    data.mode = BackgroundMode::BlurTransition;
    data.source = wallpaper;
    data.targetLogicalSize = kWindowSize;

    Window window(false, QGuiApplication::primaryScreen());
    showWindow(window, kWindowSize);
    window.applyBackground(data);

    // 同一尺寸的静态模糊层迟到时，只更新叠加层，底图保持原样
    data.rendered = blurReference(coverVisibleReference(wallpaper, kWindowSize));
    QVERIFY(!data.rendered.isNull());
    window.applyBackground(data);
    window.setBlurBackground(true);

    QVERIFY_IMAGE_CLOSE(grabWidget(window),
                        blurReference(coverVisibleReference(wallpaper, kWindowSize)),
                        kBlurCompareInset, 2.0, 12);
}

void TestWindowBackground::testDynamicRevealCrossfades()
{
    const QImage wallpaper = makeColorGrid(kWindowSize);
    const QImage fixed = makeColorGrid(kWindowSize).mirrored(false, true);
    const QImage fixedReference = coverVisibleReference(fixed, kWindowSize);

    Window window(true, QGuiApplication::primaryScreen());
    showWindow(window, kWindowSize);
    window.applyBackground(makeStaticBackground(wallpaper, kWindowSize));
    window.setBlurOpacity(1.0);

    window.applyBackground(makeFixedBackground(fixed));
    const QImage immediate = grabWidgetImmediate(window);
    const QColor immediateColor = immediate.pixelColor(immediate.width() / 2,
                                                       immediate.height() / 2);
    QVERIFY2(immediateColor.red() < 8 && immediateColor.green() < 8 && immediateColor.blue() < 8,
             "background fade did not start from opaque black");
    QVERIFY_IMAGE_DIFFERS(immediate, fixedReference, kSharpCompareInset, 5.0);

    QTest::qWait(BACKGROUND_FADE_IN_DURATION_MS + 150);
    QVERIFY_IMAGE_CLOSE(grabWidget(window), fixedReference, kSharpCompareInset, 2.0, 8);
}

void TestWindowBackground::testImmediateFixedReplacementSkipsBlackFade()
{
    const QImage coarse = makeColorGrid(kWindowSize);
    const QImage fine = makeColorGrid(kWindowSize).mirrored(false, true);

    Window window(true, QGuiApplication::primaryScreen());
    showWindow(window, kWindowSize);
    // 首次固定图仍按既有语义从黑淡入
    window.applyBackground(makeFixedBackground(coarse));
    QTest::qWait(BACKGROUND_FADE_IN_DURATION_MS + 150);
    QVERIFY_IMAGE_CLOSE(grabWidget(window), coverVisibleReference(coarse, kWindowSize),
                        kSharpCompareInset, 2.0, 8);

    // 粗图 -> 精图：Immediate 不重置不透明度，第一帧就是精修图而非黑底
    BackgroundData refined = makeFixedBackground(fine);
    refined.transition = BackgroundTransition::Immediate;
    window.applyBackground(refined);

    const QImage immediate = grabWidgetImmediate(window);
    QVERIFY_IMAGE_CLOSE(immediate, coverVisibleReference(fine, kWindowSize),
                        kSharpCompareInset, 2.0, 8);
}

void TestWindowBackground::testImmediateFixedReplacementPreservesActiveFade_data()
{
    QTest::addColumn<bool>("animated");
    QTest::newRow("active-fade") << true;
    QTest::newRow("animation-disabled") << false;
}

void TestWindowBackground::testImmediateFixedReplacementPreservesActiveFade()
{
    QFETCH(bool, animated);
    QImage coarse(kWindowSize, QImage::Format_RGB32);
    coarse.fill(Qt::red);
    QImage fine(kWindowSize, QImage::Format_RGB32);
    fine.fill(Qt::green);

    Window window(animated, QGuiApplication::primaryScreen());
    window.resize(kWindowSize);
    window.show();
    window.applyBackground(makeFixedBackground(coarse));

    QVariantAnimation *fade = nullptr;
    for (QVariantAnimation *animation : window.findChildren<QVariantAnimation *>())
    {
        if (!qobject_cast<QPropertyAnimation *>(animation))
            fade = animation;
    }
    int green = 255;
    if (animated)
    {
        QVERIFY(fade);
        QCOMPARE(fade->state(), QAbstractAnimation::Running);
        fade->pause();
        fade->setCurrentTime(fade->duration() / 5);
        green = qRound(255 * fade->currentValue().toReal());
        QVERIFY(green > 0 && green < 255);
    }

    BackgroundData refined = makeFixedBackground(fine);
    refined.transition = BackgroundTransition::Immediate;
    window.applyBackground(refined);

    const QImage frame = window.grab().toImage();
    QVERIFY(!frame.isNull());
    QVERIFY(colorNear(frame.pixelColor(frame.width() / 2, frame.height() / 2),
                      QColor(0, green, 0), 2));
    if (animated)
    {
        QCOMPARE(fade->state(), QAbstractAnimation::Paused);
        fade->setCurrentTime(fade->duration());
        const QImage finalFrame = window.grab().toImage();
        QVERIFY(!finalFrame.isNull());
        QCOMPARE(finalFrame.pixelColor(finalFrame.width() / 2, finalFrame.height() / 2),
                 QColor(Qt::green));
    }
}

void TestWindowBackground::testImmediateInitialFixedShowsOnFirstPaint()
{
    const QImage coarse = makeColorGrid(kWindowSize);

    Window window(true, QGuiApplication::primaryScreen());
    showWindow(window, kWindowSize);

    // 建窗后的第一张固定图若标记 Immediate，必须首帧就显示，而不是从黑底淡入
    BackgroundData data = makeFixedBackground(coarse);
    data.transition = BackgroundTransition::Immediate;
    window.applyBackground(data);

    QVERIFY_IMAGE_CLOSE(grabWidgetImmediate(window), coverVisibleReference(coarse, kWindowSize),
                        kSharpCompareInset, 2.0, 8);
}

void TestWindowBackground::testDynamicRevealDisabledByAnimation()
{
    const QImage wallpaper = makeColorGrid(kWindowSize);
    const QImage fixed = makeColorGrid(kWindowSize).mirrored(false, true);
    const QImage fixedReference = coverVisibleReference(fixed, kWindowSize);

    Window window(false, QGuiApplication::primaryScreen());
    showWindow(window, kWindowSize);
    window.applyBackground(makeStaticBackground(wallpaper, kWindowSize));
    window.setBlurOpacity(1.0);
    window.applyBackground(makeFixedBackground(fixed));

    QVERIFY_IMAGE_CLOSE(grabWidget(window), fixedReference, kSharpCompareInset, 2.0, 8);
}

void TestWindowBackground::testDynamicRevealResizeAborts()
{
    const QImage wallpaper = makeColorGrid(kWindowSize);
    const QImage fixed = makeColorGrid(kWindowSize).mirrored(false, true);

    Window window(true, QGuiApplication::primaryScreen());
    showWindow(window, kWindowSize);
    window.applyBackground(makeStaticBackground(wallpaper, kWindowSize));
    window.setBlurOpacity(1.0);
    window.applyBackground(makeFixedBackground(fixed));

    window.resize(kResizedWindowSize);
    QCoreApplication::processEvents();
    QTest::qWait(BACKGROUND_FADE_IN_DURATION_MS + 150);

    QVERIFY_IMAGE_CLOSE(grabWidget(window),
                        coverVisibleReference(fixed, kResizedWindowSize),
                        kSharpCompareInset, 2.0, 8);
}

void TestWindowBackground::testLowResolutionFixedImageFillsWindow()
{
    const QImage lowResolution = makeColorGrid(QSize(80, 60));

    BackgroundData data;
    data.mode = BackgroundMode::FixedImage;
    data.rendered = lowResolution;
    data.fillWindow = true;

    Window window(false, QGuiApplication::primaryScreen());
    showWindow(window, kWindowSize);
    window.applyBackground(data);

    // 降采样动态图直接铺满窗口，不再生成目标分辨率的中间缓冲
    QVERIFY_IMAGE_CLOSE(grabWidget(window),
                        stretchedReference(lowResolution, kWindowSize),
                        kSharpCompareInset, 3.0, 12);
}

QTEST_MAIN(TestWindowBackground)
#include "test-window-background.moc"
