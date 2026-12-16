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
 * Author:     liuxinhao <liuxinhao@kylinos.com.cn>
 */

// 覆盖范围：不透明宿主抓图、ScreensaverBase 式父 Effect 淡出、文本刷新与 DPR1/DPR2 裁剪。
// 真实静态/动态模糊背景、真实 CPU 占用率与认证插件文字阴影不在本文件范围，需在目标桌面验证。

#include "float-label.h"
#include "graphics-glow-effect.h"
#include "text-shadow.h"

#include <QApplication>
#include <QGraphicsEffect>
#include <QGraphicsOpacityEffect>
#include <QImage>
#include <QLabel>
#include <QPainter>
#include <QPropertyAnimation>
#include <QScreen>
#include <QSignalSpy>
#include <QTest>
#include <limits>

using namespace Kiran::ScreenSaver;

namespace
{
// 不透明浅灰底：阴影只可能让背景变暗，文字为接近白色的浅色
const QColor kBackdrop(150, 150, 150);
const int kBackdropGray = 150;
// 父 Effect 淡出后抓图整体带 alpha，统一合成到中灰底上再比较灰度
const QColor kCompositeBackdrop(128, 128, 128);

class GrabHost : public QWidget
{
public:
    explicit GrabHost(QWidget *parent = nullptr) : QWidget(parent)
    {
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        Q_UNUSED(event)
        QPainter painter(this);
        painter.fillRect(rect(), kBackdrop);
    }
};

// 像素包围盒，用于同时比较文字与阴影所在区域
struct PixelBounds
{
    int left = std::numeric_limits<int>::max();
    int top = std::numeric_limits<int>::max();
    int right = -1;
    int bottom = -1;

    bool isValid() const { return right >= left && bottom >= top; }
    int width() const { return right - left + 1; }
    int height() const { return bottom - top + 1; }
    QRect toRect() const { return QRect(QPoint(left, top), QPoint(right, bottom)); }
};

struct ShadowRegion
{
    int count = 0;
    PixelBounds bounds;
};

QLabel *makeTextLabel(QWidget *parent, int pixelSize, const QString &text)
{
    auto *label = new QLabel(text, parent);
    label->setStyleSheet(QString("QLabel{font-family:\"Noto Sans CJK SC Light\";font-size:%1px;color:#fefefe;}")
                             .arg(pixelSize));
    label->adjustSize();
    return label;
}

// Effect 首帧可能尚未写入控件缓存，抓图两次以取得稳定像素
QImage grabSettled(QWidget *widget)
{
    widget->grab();
    QCoreApplication::processEvents();
    return widget->grab().toImage();
}

bool isFullyOpaque(const QImage &image)
{
    for (int y = 0; y < image.height(); ++y)
    {
        for (int x = 0; x < image.width(); ++x)
        {
            if (qAlpha(image.pixel(x, y)) != 255)
            {
                return false;
            }
        }
    }
    return true;
}

// 文字高亮像素范围；浅色文字严格高于任何阴影灰度
PixelBounds brightBounds(const QImage &image, int threshold = 200)
{
    PixelBounds bounds;
    for (int y = 0; y < image.height(); ++y)
    {
        for (int x = 0; x < image.width(); ++x)
        {
            if (qGray(image.pixel(x, y)) <= threshold)
            {
                continue;
            }
            bounds.left = qMin(bounds.left, x);
            bounds.top = qMin(bounds.top, y);
            bounds.right = qMax(bounds.right, x);
            bounds.bottom = qMax(bounds.bottom, y);
        }
    }
    return bounds;
}

int maxGrayIn(const QImage &image, const QRect &area)
{
    int maxGray = -1;
    for (int y = area.top(); y <= area.bottom(); ++y)
    {
        for (int x = area.left(); x <= area.right(); ++x)
        {
            maxGray = qMax(maxGray, qGray(image.pixel(x, y)));
        }
    }
    return maxGray;
}

// 文字边缘之外的阴影：基线图为纯背景色、阴影图该点明显变暗；
// 透明像素与文字/抗锯齿边缘都不计入，避免只统计整图低灰度像素。
ShadowRegion surroundingShadow(const QImage &shadowed, const QImage &base, int darkness = 6)
{
    ShadowRegion region;
    for (int y = 0; y < shadowed.height(); ++y)
    {
        for (int x = 0; x < shadowed.width(); ++x)
        {
            const QRgb shadowPixel = shadowed.pixel(x, y);
            const QRgb basePixel = base.pixel(x, y);
            if (qAlpha(shadowPixel) != 255 || qAlpha(basePixel) != 255)
            {
                continue;
            }

            if (qAbs(qGray(basePixel) - kBackdropGray) > 2)
            {
                continue;
            }

            if (qGray(shadowPixel) >= kBackdropGray - darkness)
            {
                continue;
            }

            ++region.count;
            region.bounds.left = qMin(region.bounds.left, x);
            region.bounds.top = qMin(region.bounds.top, y);
            region.bounds.right = qMax(region.bounds.right, x);
            region.bounds.bottom = qMax(region.bounds.bottom, y);
        }
    }
    return region;
}

// 阴影一定比背景暗且比文字暗，可直接按灰度阈值统计
ShadowRegion darkPixels(const QImage &image, int darkness = 6)
{
    ShadowRegion region;
    for (int y = 0; y < image.height(); ++y)
    {
        for (int x = 0; x < image.width(); ++x)
        {
            const QRgb pixel = image.pixel(x, y);
            if (qAlpha(pixel) != 255 || qGray(pixel) >= kBackdropGray - darkness)
            {
                continue;
            }

            ++region.count;
            region.bounds.left = qMin(region.bounds.left, x);
            region.bounds.top = qMin(region.bounds.top, y);
            region.bounds.right = qMax(region.bounds.right, x);
            region.bounds.bottom = qMax(region.bounds.bottom, y);
        }
    }
    return region;
}

QImage compositeOnBackdrop(const QImage &image, const QColor &backdrop)
{
    QImage composed(image.size(), QImage::Format_ARGB32_Premultiplied);
    composed.fill(backdrop);
    QPainter painter(&composed);
    painter.drawImage(0, 0, image);
    painter.end();
    return composed;
}

struct GrayRange
{
    int minGray = std::numeric_limits<int>::max();
    int maxGray = -1;
};

GrayRange grayRange(const QImage &image)
{
    GrayRange range;
    for (int y = 0; y < image.height(); ++y)
    {
        for (int x = 0; x < image.width(); ++x)
        {
            const int gray = qGray(image.pixel(x, y));
            range.minGray = qMin(range.minGray, gray);
            range.maxGray = qMax(range.maxGray, gray);
        }
    }
    return range;
}

int maxGrayDiff(const QImage &lhs, const QImage &rhs)
{
    if (lhs.size() != rhs.size())
    {
        return std::numeric_limits<int>::max();
    }

    int maxDiff = 0;
    for (int y = 0; y < lhs.height(); ++y)
    {
        for (int x = 0; x < lhs.width(); ++x)
        {
            maxDiff = qMax(maxDiff, qAbs(qGray(lhs.pixel(x, y)) - qGray(rhs.pixel(x, y))));
        }
    }
    return maxDiff;
}
}  // namespace

class TestTextShadow : public QObject
{
    Q_OBJECT

private slots:
    void testShadowInstalledWithExpectedStyle();
    void testShadowRendersDarkerSurroundingPixels();
    void testShadowWithParentOpacity();
    void testShadowUpdatesWithoutClipping();
    void testShadowNotClippedAtHighDpr();
    void testExistingEffectNotReplaced();
    void testFloatLabelOnlyTextGetsShadow();
};

void TestTextShadow::testShadowInstalledWithExpectedStyle()
{
    QLabel label;
    installTextShadow(&label);

    auto *effect = qobject_cast<GraphicsGlowEffect *>(label.graphicsEffect());
    QVERIFY2(effect, "installTextShadow must install GraphicsGlowEffect");

    // 基线实测冻结的参数；draw() 未实现 X/Y 位移，偏移保持 0
    QCOMPARE(effect->xOffset(), 0.0);
    QCOMPARE(effect->yOffset(), 0.0);
    QCOMPARE(effect->distance(), 2.0);
    QCOMPARE(effect->blurRadius(), 6.0);
    QCOMPARE(effect->color(), QColor(0, 0, 0, 160));
    QCOMPARE(effect->opacity(), 1.0);
    QVERIFY(effect->isEnabled());

    // Effect 由目标控件所有，随控件销毁
    QCOMPARE(effect->parent(), static_cast<QObject *>(&label));

    // 8px 绘制扩散范围（distance 2 + blur 6）
    QCOMPARE(effect->boundingRectFor(QRectF(0, 0, 100, 20)), QRectF(-8, -8, 116, 36));
}

void TestTextShadow::testShadowRendersDarkerSurroundingPixels()
{
    GrabHost host;
    host.resize(480, 220);

    QLabel *label = makeTextLabel(&host, 48, "12:34");
    label->move(120, 70);

    host.show();
    const QImage base = grabSettled(&host);
    QVERIFY(isFullyOpaque(base));

    installTextShadow(label);
    const QImage shadowed = grabSettled(&host);
    QCOMPARE(shadowed.size(), base.size());
    QVERIFY(isFullyOpaque(shadowed));

    const PixelBounds text = brightBounds(base);
    QVERIFY2(text.isValid(), "text glyphs not found in baseline grab");

    const ShadowRegion shadow = surroundingShadow(shadowed, base);
    QVERIFY2(shadow.count >= 300,
             qPrintable(QString("only %1 darkened background pixels around text").arg(shadow.count)));
    QVERIFY(shadow.bounds.isValid());

    // 四边均应出现紧贴文字的阴影，且不能扩散成整图压暗
    QVERIFY2(text.left - shadow.bounds.left >= 1 && text.left - shadow.bounds.left <= 12,
             qPrintable(QString("left shadow extension=%1").arg(text.left - shadow.bounds.left)));
    QVERIFY2(shadow.bounds.right - text.right >= 1 && shadow.bounds.right - text.right <= 12,
             qPrintable(QString("right shadow extension=%1").arg(shadow.bounds.right - text.right)));
    QVERIFY2(text.top - shadow.bounds.top >= 1 && text.top - shadow.bounds.top <= 12,
             qPrintable(QString("top shadow extension=%1").arg(text.top - shadow.bounds.top)));
    QVERIFY2(shadow.bounds.bottom - text.bottom >= 1 && shadow.bounds.bottom - text.bottom <= 12,
             qPrintable(QString("bottom shadow extension=%1").arg(shadow.bounds.bottom - text.bottom)));

    // 文字本体仍按原始亮度绘制，阴影只存在于边缘外
    QVERIFY2(maxGrayIn(shadowed, text.toRect()) >= 248,
             "text glyphs were dimmed by their own shadow");

    int changedGlyphPixels = 0;
    int glyphPixels = 0;
    for (int y = text.top; y <= text.bottom; ++y)
    {
        for (int x = text.left; x <= text.right; ++x)
        {
            // 只比较接近实心的字形内部；抗锯齿边缘会按覆盖率混入少量阴影，属正常绘制
            if (qGray(base.pixel(x, y)) <= 250)
            {
                continue;
            }
            ++glyphPixels;
            if (qAbs(qGray(base.pixel(x, y)) - qGray(shadowed.pixel(x, y))) > 2)
            {
                ++changedGlyphPixels;
            }
        }
    }
    QVERIFY(glyphPixels > 0);
    QVERIFY2(changedGlyphPixels * 10 <= glyphPixels,
             qPrintable(QString("shadow altered %1 of %2 glyph pixels")
                            .arg(changedGlyphPixels)
                            .arg(glyphPixels)));
}

void TestTextShadow::testShadowWithParentOpacity()
{
    GrabHost host;
    host.resize(300, 150);

    // 与 ScreensaverBase 相同：父 Effect 只做透明度动画，distance/blur 为 0
    auto *parentEffect = new GraphicsGlowEffect(&host);
    parentEffect->setXOffset(2);
    parentEffect->setYOffset(2);
    parentEffect->setDistance(0);
    parentEffect->setBlurRadius(0);
    host.setGraphicsEffect(parentEffect);

    QLabel *label = makeTextLabel(&host, 60, "12:34");
    label->move(40, 40);
    installTextShadow(label);
    auto *childEffect = qobject_cast<GraphicsGlowEffect *>(label->graphicsEffect());
    QVERIFY(childEffect);

    host.show();
    const QImage full = grabSettled(&host);
    const GrayRange fullRange = grayRange(compositeOnBackdrop(full, kCompositeBackdrop));
    QVERIFY2(fullRange.maxGray >= 248, "text is not fully bright before fading");
    QVERIFY2(fullRange.minGray <= kBackdropGray - 20, "shadow is missing before fading");

    // 父 Effect 淡出：文字与阴影必须一起减弱，而不是只压暗其中一方
    QPropertyAnimation fadeOut(parentEffect, "opacity", &host);
    fadeOut.setDuration(120);
    fadeOut.setStartValue(1.0);
    fadeOut.setEndValue(0.35);
    QSignalSpy fadeOutSpy(&fadeOut, &QPropertyAnimation::finished);
    fadeOut.start();
    QVERIFY(fadeOutSpy.wait(3000));

    const QImage faded = grabSettled(&host);
    const GrayRange fadedRange = grayRange(compositeOnBackdrop(faded, kCompositeBackdrop));
    QVERIFY2(fadedRange.maxGray <= fullRange.maxGray - 40,
             qPrintable(QString("text did not fade: max %1 -> %2")
                            .arg(fullRange.maxGray)
                            .arg(fadedRange.maxGray)));
    QVERIFY2(fadedRange.minGray >= fullRange.minGray + 15,
             qPrintable(QString("shadow did not fade: min %1 -> %2")
                            .arg(fullRange.minGray)
                            .arg(fadedRange.minGray)));

    // 淡出期间子 Effect 参数保持不变
    QCOMPARE(childEffect->distance(), 2.0);
    QCOMPARE(childEffect->blurRadius(), 6.0);
    QCOMPARE(childEffect->color(), QColor(0, 0, 0, 160));
    QCOMPARE(childEffect->opacity(), 1.0);
    QCOMPARE(label->graphicsEffect(), static_cast<QGraphicsEffect *>(childEffect));

    // 动画完成后透明度与像素表现恢复
    QPropertyAnimation fadeIn(parentEffect, "opacity", &host);
    fadeIn.setDuration(120);
    fadeIn.setStartValue(0.35);
    fadeIn.setEndValue(1.0);
    QSignalSpy fadeInSpy(&fadeIn, &QPropertyAnimation::finished);
    fadeIn.start();
    QVERIFY(fadeInSpy.wait(3000));
    QVERIFY(qFuzzyCompare(parentEffect->opacity(), 1.0));

    const QImage restored = grabSettled(&host);
    QVERIFY2(maxGrayDiff(restored, full) <= 2,
             qPrintable(QString("restored frame differs by %1 gray levels").arg(maxGrayDiff(restored, full))));
}

void TestTextShadow::testShadowUpdatesWithoutClipping()
{
    GrabHost host;
    host.resize(600, 260);

    QLabel *label = makeTextLabel(&host, 48, "12:34");
    label->move(120, 90);
    installTextShadow(label);
    auto *effect = label->graphicsEffect();
    QVERIFY(effect);

    host.show();
    const QImage first = grabSettled(&host);
    const PixelBounds firstText = brightBounds(first);
    QVERIFY(firstText.isValid());

    // 时钟文本刷新并变长，控件尺寸随之变化
    label->setText("Monday 23:59:59");
    label->adjustSize();
    const QImage updated = grabSettled(&host);
    const PixelBounds updatedText = brightBounds(updated);
    QVERIFY(updatedText.isValid());
    QVERIFY2(updatedText.width() > firstText.width() + 100,
             "label did not grow after text update");
    QVERIFY2(maxGrayIn(updated, updatedText.toRect()) >= 240,
             "updated text is not visible");
    QCOMPARE(label->graphicsEffect(), effect);

    const ShadowRegion shadow = darkPixels(updated);
    QVERIFY2(shadow.count >= 300,
             qPrintable(QString("only %1 shadow pixels after update").arg(shadow.count)));

    // 阴影随新文本重排，且四边完整、不贴宿主边界
    QVERIFY(shadow.bounds.left < updatedText.left);
    QVERIFY(shadow.bounds.top < updatedText.top);
    QVERIFY(shadow.bounds.right > updatedText.right);
    QVERIFY(shadow.bounds.bottom > updatedText.bottom);
    QVERIFY2(shadow.bounds.left >= 4 && shadow.bounds.top >= 4 &&
                 shadow.bounds.right <= updated.width() - 5 &&
                 shadow.bounds.bottom <= updated.height() - 5,
             "shadow touches grab border, likely clipped");

    // 旧文字右边界之外出现新阴影，证明文本变宽后阴影未被旧尺寸裁掉
    int rightShadowPixels = 0;
    for (int y = updatedText.top; y <= updatedText.bottom; ++y)
    {
        for (int x = firstText.right + 1; x < updated.width(); ++x)
        {
            if (qGray(updated.pixel(x, y)) < kBackdropGray - 6)
            {
                ++rightShadowPixels;
            }
        }
    }
    QVERIFY2(rightShadowPixels >= 20,
             qPrintable(QString("no shadow beyond old text width: %1").arg(rightShadowPixels)));
}

void TestTextShadow::testShadowNotClippedAtHighDpr()
{
    QScreen *screen = QGuiApplication::primaryScreen();
    const qreal dpr = screen ? screen->devicePixelRatio() : 1.0;
    const bool expectDpr2 = qEnvironmentVariableIsSet("KIRAN_TEST_EXPECT_DPR2");

    // 专用进程必须真正运行在 DPR2，否则视为测试环境失效而不是跳过
    if (expectDpr2)
    {
        QVERIFY2(qFuzzyCompare(dpr, 2.0),
                 qPrintable(QString("expected DPR2 environment, got DPR=%1").arg(dpr)));
    }
    else if (!qFuzzyCompare(dpr, 2.0))
    {
        QSKIP("requires offscreen QT_SCALE_FACTOR=2 environment");
    }

    GrabHost host;
    host.resize(480, 220);

    QLabel *label = makeTextLabel(&host, 48, "12:34");
    label->move(120, 70);

    host.show();
    const QImage base = grabSettled(&host);
    QCOMPARE(base.devicePixelRatio(), 2.0);
    QCOMPARE(base.size(), QSize(960, 440));
    QVERIFY(isFullyOpaque(base));

    installTextShadow(label);
    const QImage shadowed = grabSettled(&host);
    QCOMPARE(shadowed.devicePixelRatio(), 2.0);
    QCOMPARE(shadowed.size(), base.size());

    const PixelBounds text = brightBounds(base);
    QVERIFY(text.isValid());

    const ShadowRegion shadow = surroundingShadow(shadowed, base);
    QVERIFY2(shadow.count >= 2000,
             qPrintable(QString("only %1 darkened pixels at DPR2").arg(shadow.count)));
    QVERIFY(shadow.bounds.isValid());

    // DPR2 下模糊/距离按物理像素放大，阴影仍完整落在抓图内部
    QVERIFY2(text.left - shadow.bounds.left >= 5,
             qPrintable(QString("left extension=%1").arg(text.left - shadow.bounds.left)));
    QVERIFY2(shadow.bounds.right - text.right >= 4,
             qPrintable(QString("right extension=%1").arg(shadow.bounds.right - text.right)));
    QVERIFY2(text.top - shadow.bounds.top >= 5,
             qPrintable(QString("top extension=%1").arg(text.top - shadow.bounds.top)));
    QVERIFY2(shadow.bounds.bottom - text.bottom >= 3,
             qPrintable(QString("bottom extension=%1").arg(shadow.bounds.bottom - text.bottom)));
    QVERIFY2(shadow.bounds.left >= 8 && shadow.bounds.top >= 8 &&
                 shadow.bounds.right <= shadowed.width() - 9 &&
                 shadow.bounds.bottom <= shadowed.height() - 9,
             "DPR2 shadow is clipped by grab border");
}

void TestTextShadow::testExistingEffectNotReplaced()
{
    // 空目标直接返回
    installTextShadow(nullptr);

    // 已有其他 Effect：保留原 Effect 及其参数，不静默替换
    QLabel opacityLabel;
    auto *opacityEffect = new QGraphicsOpacityEffect(&opacityLabel);
    opacityEffect->setOpacity(0.5);
    opacityLabel.setGraphicsEffect(opacityEffect);

    installTextShadow(&opacityLabel);
    QCOMPARE(opacityLabel.graphicsEffect(), static_cast<QGraphicsEffect *>(opacityEffect));
    QVERIFY(!qobject_cast<GraphicsGlowEffect *>(opacityLabel.graphicsEffect()));
    QCOMPARE(opacityEffect->opacity(), 0.5);

    // 已有 GlowEffect 时同样不覆盖自定义参数
    QLabel glowLabel;
    auto *customEffect = new GraphicsGlowEffect(&glowLabel);
    customEffect->setDistance(9);
    customEffect->setBlurRadius(3);
    customEffect->setColor(QColor(255, 0, 0, 90));
    glowLabel.setGraphicsEffect(customEffect);

    installTextShadow(&glowLabel);
    QCOMPARE(glowLabel.graphicsEffect(), static_cast<QGraphicsEffect *>(customEffect));
    QCOMPARE(customEffect->distance(), 9.0);
    QCOMPARE(customEffect->blurRadius(), 3.0);
    QCOMPARE(customEffect->color(), QColor(255, 0, 0, 90));
}

void TestTextShadow::testFloatLabelOnlyTextGetsShadow()
{
    GrabHost host;
    host.resize(400, 200);

    auto *floatLabel = new FloatLabel(&host);
    floatLabel->setText("Click to unlock");

    // 透明图标只占位，不参与阴影像素统计
    QPixmap icon(16, 16);
    icon.fill(Qt::transparent);
    floatLabel->setPixmap(icon, QSize(16, 16));
    floatLabel->setAnchor(0.5, 0.5);

    QLabel *textLabel = nullptr;
    QList<QLabel *> iconLabels;
    for (QLabel *label : floatLabel->findChildren<QLabel *>())
    {
        if (label->text() == "Click to unlock")
        {
            textLabel = label;
        }
        else
        {
            iconLabels.append(label);
        }
    }
    QVERIFY2(textLabel, "float label text widget not found");
    QCOMPARE(iconLabels.size(), 1);

    auto *textEffect = qobject_cast<GraphicsGlowEffect *>(textLabel->graphicsEffect());
    QVERIFY2(textEffect, "float label text has no text shadow");
    QCOMPARE(textEffect->distance(), 2.0);
    QCOMPARE(textEffect->blurRadius(), 6.0);
    QCOMPARE(textEffect->color(), QColor(0, 0, 0, 160));
    QVERIFY2(!iconLabels.first()->graphicsEffect(), "icon label must not get a text shadow");

    host.show();
    const QImage image = grabSettled(&host);
    const PixelBounds text = brightBounds(image, 180);
    QVERIFY2(text.isValid(), "float label text not visible");

    const ShadowRegion shadow = darkPixels(image);
    QVERIFY(shadow.count >= 100);
    QVERIFY(shadow.bounds.isValid());

    // 阴影四边都在文字之外，并且完整落在 FloatLabel 自身范围内（布局需预留边距）
    QVERIFY(shadow.bounds.left < text.left);
    QVERIFY(shadow.bounds.right > text.right);
    QVERIFY(shadow.bounds.top < text.top);
    QVERIFY(shadow.bounds.bottom > text.bottom);
    QVERIFY2(shadow.bounds.left > floatLabel->x() &&
                 shadow.bounds.top > floatLabel->y() &&
                 shadow.bounds.right < floatLabel->x() + floatLabel->width() - 1 &&
                 shadow.bounds.bottom < floatLabel->y() + floatLabel->height() - 1,
             qPrintable(QString("shadow clipped: shadow(%1,%2..%3,%4) floatLabel(%5,%6 %7x%8)")
                            .arg(shadow.bounds.left)
                            .arg(shadow.bounds.top)
                            .arg(shadow.bounds.right)
                            .arg(shadow.bounds.bottom)
                            .arg(floatLabel->x())
                            .arg(floatLabel->y())
                            .arg(floatLabel->width())
                            .arg(floatLabel->height())));
}

QTEST_MAIN(TestTextShadow)
#include "test-text-shadow.moc"
