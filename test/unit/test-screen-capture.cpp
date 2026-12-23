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

#include "screen-capture.h"

#include <QApplication>
#include <QColor>
#include <QGuiApplication>
#include <QPainter>
#include <QPixmap>
#include <QScreen>
#include <QTest>
#include <QWidget>
#include <QWindow>

#include <limits>
#include <memory>
#include <vector>

using namespace Kiran::ScreenSaver;

namespace
{
// 测试用逻辑尺寸与 DPR：100x80@2 应得到 200x160 物理像素
const QSize kLogicalSize(100, 80);
const qreal kTestDpr = 2.0;
const QSize kPhysicalSize(200, 160);
// 纯色窗口抓图的渲染误差容忍值
const int kColorTolerance = 10;

// xcb 内容用例的全屏纯色窗口：按屏设置几何，等价于受控桌面
class SolidColorWindow : public QWidget
{
public:
    SolidColorWindow(QScreen* screen, const QColor& color) : m_color(color)
    {
        setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
        winId();
        windowHandle()->setScreen(screen);
        setGeometry(screen->geometry());
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), m_color);
    }

private:
    QColor m_color;
};

ScreenInfo infoForGeometry(const QSize& logicalSize, qreal dpr = 1.0)
{
    ScreenInfo info;
    info.token = 1;
    info.geometry = QRect(QPoint(0, 0), logicalSize);
    info.devicePixelRatio = dpr;
    return info;
}

// 按当前真实屏幕填写快照，字段来源与 ScreenManager 一致
ScreenInfo snapshotOf(QScreen* screen)
{
    return ScreenInfo::fromScreen(screen, 1);
}

QImage makeImage(const QSize& size)
{
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::darkGray);
    return image;
}

QString sizeText(const QSize& size)
{
    return QStringLiteral("%1x%2").arg(size.width()).arg(size.height());
}

bool colorNear(const QColor& actual, const QColor& expected)
{
    return qAbs(actual.red() - expected.red()) <= kColorTolerance &&
           qAbs(actual.green() - expected.green()) <= kColorTolerance &&
           qAbs(actual.blue() - expected.blue()) <= kColorTolerance;
}

// 中心与四象限多点采样，避免只命中单个异常像素
bool imageHasSolidColor(const QImage& image, const QColor& expected)
{
    if (image.isNull())
        return false;

    const QPointF samples[] = {
        QPointF(0.5, 0.5),
        QPointF(0.25, 0.25),
        QPointF(0.75, 0.25),
        QPointF(0.25, 0.75),
        QPointF(0.75, 0.75),
    };
    for (const QPointF& sample : samples)
    {
        const QColor actual = image.pixelColor(qRound(image.width() * sample.x()),
                                               qRound(image.height() * sample.y()));
        if (!colorNear(actual, expected))
            return false;
    }

    return true;
}

// 合成“整块虚拟桌面”抓图：左半红色、右半蓝色，用于校验按屏裁剪的内容归属
QImage makeDesktopImage(const QSize& size)
{
    QImage image(size, QImage::Format_RGB32);
    image.fill(QColor(0xff, 0x22, 0x00));

    const int half = size.width() / 2;
    QPainter painter(&image);
    painter.fillRect(QRect(half, 0, size.width() - half, size.height()), QColor(0x00, 0x66, 0xcc));
    return image;
}

// 由虚拟桌面坐标系中的相对矩形构造 QScreen::geometry() 坐标
QRect screenGeometryFromVirtualDesktop(const QRect& virtualGeometry, const QRect& localGeometry)
{
    return localGeometry.translated(virtualGeometry.topLeft());
}
}  // namespace

class TestScreenCapture : public QObject
{
    Q_OBJECT
private slots:
    void testNullScreenFails();
    void testZeroTokenFails();
    void testUnsupportedPlatformFails();
    void testInvalidGeometryOrDprFails();
    void testMatchingSizeSucceeds();
    void testOnePixelRoundingTolerance();
    void testSizeMismatchFails();
    void testCropScreenFromVirtualDesktop();
    void testCropScreenFromVirtualDesktopWithDpr();
    void testCropScreenFromVirtualDesktopRejectsNonDesktop();
    void testCropScreenFromVirtualDesktopRejectsOutsideRect();
    void testXcbCaptureMatchesScreen();
    void testXcbCaptureContent();
};

void TestScreenCapture::testNullScreenFails()
{
    // 有效几何但 screen 为空：必须在抓图前失败，且不返回图像
    ScreenInfo info = infoForGeometry(kLogicalSize, kTestDpr);
    QVERIFY(info.screen == nullptr);

    const CaptureResult result = ScreenCapture::capture(info);

    QVERIFY(!result.success());
    QVERIFY(result.image.isNull());
    QVERIFY(!result.error.isEmpty());
}

void TestScreenCapture::testZeroTokenFails()
{
    // 0 是无效令牌（与 background-types 约定一致），必须在抓图前拒绝
    QScreen* screen = QGuiApplication::primaryScreen();
    QVERIFY(screen != nullptr);

    ScreenInfo info = snapshotOf(screen);
    info.token = 0;

    const CaptureResult result = ScreenCapture::capture(info);

    QVERIFY(!result.success());
    QVERIFY(result.image.isNull());
    QVERIFY(result.error.contains(QStringLiteral("token")));
}

void TestScreenCapture::testUnsupportedPlatformFails()
{
    // 该用例依赖非 xcb 后端（CTest 默认 offscreen）；xcb 运行由 test-screen-capture-xcb 覆盖
    if (QGuiApplication::platformName() == QLatin1String("xcb"))
        QSKIP("requires a non-xcb QPA backend");

    QScreen* screen = QGuiApplication::primaryScreen();
    QVERIFY(screen != nullptr);

    const CaptureResult result = ScreenCapture::capture(snapshotOf(screen));

    // 有效屏幕也必须因平台不支持而失败，不能把 offscreen 的空抓图当作成功
    QVERIFY(!result.success());
    QVERIFY(result.image.isNull());
    QVERIFY(result.error.contains(QStringLiteral("unsupported platform")));
}

void TestScreenCapture::testInvalidGeometryOrDprFails()
{
    QScreen* screen = QGuiApplication::primaryScreen();
    QVERIFY(screen != nullptr);

    QImage validImage = makeImage(kPhysicalSize);
    const int intMax = std::numeric_limits<int>::max();
    const QList<QSize> invalidSizes = {
        QSize(0, kLogicalSize.height()),
        QSize(kLogicalSize.width(), 0),
        QSize(-1, kLogicalSize.height()),
        QSize(kLogicalSize.width(), -5),
        // 乘 DPR 后溢出 int
        QSize(intMax, 10),
        QSize(2000000000, 100),
    };

    for (const QSize& size : invalidSizes)
    {
        const ScreenInfo info = infoForGeometry(size, kTestDpr);
        QVERIFY2(expectedPixelSize(info).isEmpty(),
                 qPrintable(QStringLiteral("size %1 should be rejected").arg(sizeText(size))));

        QString error;
        QVERIFY(!validateCaptureImage(validImage, info, error));
        QVERIFY(!error.isEmpty());

        // capture 也必须拒绝，且不携带图像
        ScreenInfo captureInfo = info;
        captureInfo.screen = screen;
        const CaptureResult result = ScreenCapture::capture(captureInfo);
        QVERIFY(!result.success());
        QVERIFY(result.image.isNull());
        QVERIFY(!result.error.isEmpty());
    }

    const QList<qreal> invalidRatios = {
        0.0,
        -1.0,
        -0.5,
        std::numeric_limits<qreal>::quiet_NaN(),
        std::numeric_limits<qreal>::infinity(),
        -std::numeric_limits<qreal>::infinity(),
    };

    for (qreal ratio : invalidRatios)
    {
        const ScreenInfo info = infoForGeometry(kLogicalSize, ratio);
        QVERIFY(expectedPixelSize(info).isEmpty());

        QString error;
        QVERIFY(!validateCaptureImage(validImage, info, error));
        QVERIFY(!error.isEmpty());

        ScreenInfo captureInfo = info;
        captureInfo.screen = screen;
        const CaptureResult result = ScreenCapture::capture(captureInfo);
        QVERIFY(!result.success());
        QVERIFY(result.image.isNull());
        QVERIFY(!result.error.isEmpty());
    }

    // 空图即使尺寸字段相符也必须失败，并给出明确错误
    QString error;
    QVERIFY(!validateCaptureImage(QImage(), infoForGeometry(kLogicalSize, kTestDpr), error));
    QVERIFY(!error.isEmpty());
}

void TestScreenCapture::testMatchingSizeSucceeds()
{
    const ScreenInfo info = infoForGeometry(kLogicalSize, kTestDpr);
    QCOMPARE(expectedPixelSize(info), kPhysicalSize);

    QString error = QStringLiteral("stale error");
    QVERIFY(validateCaptureImage(makeImage(kPhysicalSize), info, error));
    QVERIFY(error.isEmpty());
}

void TestScreenCapture::testOnePixelRoundingTolerance()
{
    // 533*1.5=799.5，Qt 取整可能落在 799/800，单轴 ±1px 必须接受
    const ScreenInfo info = infoForGeometry(QSize(533, 400), 1.5);
    QCOMPARE(expectedPixelSize(info), QSize(800, 600));

    const QList<QSize> tolerated = {
        QSize(799, 600),
        QSize(801, 600),
        QSize(800, 599),
        QSize(800, 601),
        QSize(799, 599),
        QSize(801, 601),
    };

    for (const QSize& size : tolerated)
    {
        QString error;
        QVERIFY2(validateCaptureImage(makeImage(size), info, error),
                 qPrintable(QStringLiteral("size %1 should be tolerated: %2")
                                .arg(sizeText(size), error)));
        QVERIFY(error.isEmpty());
    }
}

void TestScreenCapture::testSizeMismatchFails()
{
    const ScreenInfo info = infoForGeometry(kLogicalSize, kTestDpr);
    const QList<QSize> mismatched = {
        QSize(198, 160),
        QSize(202, 160),
        QSize(200, 158),
        QSize(200, 162),
        QSize(100, 80),
    };

    for (const QSize& size : mismatched)
    {
        QString error;
        QVERIFY2(!validateCaptureImage(makeImage(size), info, error),
                 qPrintable(QStringLiteral("size %1 should be rejected").arg(sizeText(size))));
        QVERIFY(!error.isEmpty());
    }
}

void TestScreenCapture::testCropScreenFromVirtualDesktop()
{
    QScreen* primary = QGuiApplication::primaryScreen();
    QVERIFY(primary != nullptr);
    const QRect virtualGeometry = primary->virtualGeometry();
    QVERIFY(virtualGeometry.width() >= 4 && virtualGeometry.height() >= 2);

    const QImage desktopImage = makeDesktopImage(virtualGeometry.size());
    const int half = virtualGeometry.width() / 2;

    // 右半屏：从整桌面抓图中裁出右半边（蓝色）
    ScreenInfo right;
    right.token = 2;
    right.screen = primary;
    right.geometry = screenGeometryFromVirtualDesktop(
        virtualGeometry, QRect(half, 0, virtualGeometry.width() - half, virtualGeometry.height()));
    right.devicePixelRatio = 1.0;

    QString error;
    const QImage rightCropped = cropScreenFromVirtualDesktop(desktopImage, right, error);
    QVERIFY2(!rightCropped.isNull(), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(rightCropped.size(), right.geometry.size());
    QVERIFY(imageHasSolidColor(rightCropped, QColor(0x00, 0x66, 0xcc)));

    // 左半屏：裁出左半边（红色）
    ScreenInfo left;
    left.token = 1;
    left.screen = primary;
    left.geometry = screenGeometryFromVirtualDesktop(
        virtualGeometry, QRect(0, 0, half, virtualGeometry.height()));
    left.devicePixelRatio = 1.0;

    const QImage leftCropped = cropScreenFromVirtualDesktop(desktopImage, left, error);
    QVERIFY2(!leftCropped.isNull(), qPrintable(error));
    QCOMPARE(leftCropped.size(), left.geometry.size());
    QVERIFY(imageHasSolidColor(leftCropped, QColor(0xff, 0x22, 0x00)));
}

void TestScreenCapture::testCropScreenFromVirtualDesktopWithDpr()
{
    QScreen* primary = QGuiApplication::primaryScreen();
    QVERIFY(primary != nullptr);
    const QRect virtualGeometry = primary->virtualGeometry();
    QVERIFY(virtualGeometry.width() >= 4 && virtualGeometry.height() >= 2);

    // 逻辑几何与整桌面抓图的物理像素为 2 倍关系
    const QSize desktopPixels(virtualGeometry.width() * 2, virtualGeometry.height() * 2);
    const QImage desktopImage = makeDesktopImage(desktopPixels);
    const int half = virtualGeometry.width() / 2;

    ScreenInfo right;
    right.token = 2;
    right.screen = primary;
    right.geometry = screenGeometryFromVirtualDesktop(
        virtualGeometry, QRect(half, 0, virtualGeometry.width() - half, virtualGeometry.height()));
    right.devicePixelRatio = 2.0;

    QString error;
    const QImage cropped = cropScreenFromVirtualDesktop(desktopImage, right, error);
    QVERIFY2(!cropped.isNull(), qPrintable(error));
    QCOMPARE(cropped.size(), QSize(right.geometry.width() * 2, right.geometry.height() * 2));
    QVERIFY(imageHasSolidColor(cropped, QColor(0x00, 0x66, 0xcc)));
}

void TestScreenCapture::testCropScreenFromVirtualDesktopRejectsNonDesktop()
{
    QScreen* primary = QGuiApplication::primaryScreen();
    QVERIFY(primary != nullptr);
    const QRect virtualGeometry = primary->virtualGeometry();
    QVERIFY(virtualGeometry.width() >= 4 && virtualGeometry.height() >= 2);

    // 图像尺寸不是整块虚拟桌面（只有一半宽）：不能按整桌面裁剪
    ScreenInfo info;
    info.token = 1;
    info.screen = primary;
    info.geometry = screenGeometryFromVirtualDesktop(
        virtualGeometry, QRect(0, 0, virtualGeometry.width() / 2, virtualGeometry.height()));
    info.devicePixelRatio = 1.0;

    const QImage halfImage = makeDesktopImage(info.geometry.size());
    QString error;
    QVERIFY(cropScreenFromVirtualDesktop(halfImage, info, error).isNull());
    QVERIFY(!error.isEmpty());
}

void TestScreenCapture::testCropScreenFromVirtualDesktopRejectsOutsideRect()
{
    QScreen* primary = QGuiApplication::primaryScreen();
    QVERIFY(primary != nullptr);
    const QRect virtualGeometry = primary->virtualGeometry();
    QVERIFY(virtualGeometry.width() >= 4 && virtualGeometry.height() >= 2);

    const QImage desktopImage = makeDesktopImage(virtualGeometry.size());

    // 声明的屏幕矩形超出整桌面抓图范围：拒绝裁剪
    ScreenInfo info;
    info.token = 3;
    info.screen = primary;
    info.geometry = screenGeometryFromVirtualDesktop(
        virtualGeometry, QRect(virtualGeometry.width(), 0, 100, virtualGeometry.height()));
    info.devicePixelRatio = 1.0;

    QString error;
    QVERIFY(cropScreenFromVirtualDesktop(desktopImage, info, error).isNull());
    QVERIFY(!error.isEmpty());
}

void TestScreenCapture::testXcbCaptureMatchesScreen()
{
    if (QGuiApplication::platformName() != QLatin1String("xcb"))
        QSKIP("requires the xcb QPA backend");

    QScreen* screen = QGuiApplication::primaryScreen();
    QVERIFY(screen != nullptr);

    const ScreenInfo info = snapshotOf(screen);
    const QSize expected = expectedPixelSize(info);
    QVERIFY(expected.isValid());

    const CaptureResult result = ScreenCapture::capture(info);

    QVERIFY2(result.success(), qPrintable(result.error));
    QVERIFY(!result.image.isNull());
    QCOMPARE(result.image.devicePixelRatio(), 1.0);
    const QImage original = screen->grabWindow(0).toImage();
    QVERIFY(!original.isNull());
    const auto expectedFormat = original.format() == QImage::Format_RGB32
                                    ? QImage::Format_RGB32
                                    : QImage::Format_ARGB32_Premultiplied;
    QCOMPARE(result.image.format(), expectedFormat);
    QVERIFY(qAbs(result.image.width() - expected.width()) <= 1);
    QVERIFY(qAbs(result.image.height() - expected.height()) <= 1);
}

void TestScreenCapture::testXcbCaptureContent()
{
    if (QGuiApplication::platformName() != QLatin1String("xcb"))
        QSKIP("requires the xcb QPA backend");

    const QList<QScreen*> screens = QGuiApplication::screens();
    QVERIFY(!screens.isEmpty());

    // 两屏使用差异明显的纯色；单屏环境只覆盖第一种颜色
    const QList<QColor> colors = {
        QColor(0xff, 0x22, 0x00),
        QColor(0x00, 0x66, 0xcc),
    };
    const int windowCount = qMin(screens.size(), colors.size());

    // 用智能指针保证断言提前返回时覆盖窗口也会被销毁
    std::vector<std::unique_ptr<SolidColorWindow>> windows;
    for (int i = 0; i < windowCount; ++i)
    {
        windows.emplace_back(new SolidColorWindow(screens.at(i), colors.at(i)));
        windows.back()->show();
    }

    // 无窗口管理器时需要事件循环完成映射与首帧绘制；qWait 自身会处理事件
    QTest::qWait(500);

    QList<CaptureResult> results;
    for (int i = 0; i < windowCount; ++i)
    {
        ScreenInfo info = snapshotOf(screens.at(i));
        info.token = ScreenToken(i + 1);
        const CaptureResult result = ScreenCapture::capture(info);
        results.append(result);

        QVERIFY2(result.success(), qPrintable(QStringLiteral("screen %1: %2").arg(i).arg(result.error)));
        QVERIFY2(imageHasSolidColor(result.image, colors.at(i)),
                 qPrintable(QStringLiteral("screen %1 image should be filled with %2")
                                .arg(i)
                                .arg(colors.at(i).name())));
    }

    if (windowCount >= 2)
    {
        // 两块屏必须各自对应自己的颜色，排除同尺寸抓错屏
        QVERIFY(!imageHasSolidColor(results.at(0).image, colors.at(1)));
        QVERIFY(!imageHasSolidColor(results.at(1).image, colors.at(0)));
    }
    else
    {
        QWARN("only one QScreen available: dual-screen content coverage not exercised");
    }

    windows.clear();
    QApplication::processEvents();
}

QTEST_MAIN(TestScreenCapture)

#include "test-screen-capture.moc"
