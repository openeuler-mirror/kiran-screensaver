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

#include <QCoreApplication>
#include <QGuiApplication>
#include <QPixmap>
#include <QScreen>
#include <QThread>

#include <limits>

#include <qt5-log-i.h>

namespace Kiran
{
namespace ScreenSaver
{
namespace
{
// 物理尺寸单轴允许的取整误差
const int kPixelTolerance = 1;

// 校验几何与 DPR 并计算期望物理尺寸，错误信息不涉及任何图像内容
bool resolveExpectedPixelSize(const ScreenInfo& screen, QSize& expected, QString& error)
{
    const QRect& geometry = screen.geometry;
    if (geometry.width() <= 0 || geometry.height() <= 0)
    {
        error = QStringLiteral("invalid logical geometry %1x%2")
                    .arg(geometry.width())
                    .arg(geometry.height());
        return false;
    }

    const qreal dpr = screen.devicePixelRatio;
    if (!qIsFinite(dpr) || dpr <= 0.0)
    {
        error = QStringLiteral("invalid device pixel ratio %1").arg(dpr);
        return false;
    }

    const double scaledWidth = geometry.width() * dpr;
    const double scaledHeight = geometry.height() * dpr;
    const double intMax = static_cast<double>(std::numeric_limits<int>::max());
    if (!qIsFinite(scaledWidth) || !qIsFinite(scaledHeight) || scaledWidth > intMax || scaledHeight > intMax)
    {
        error = QStringLiteral("expected pixel size overflows int for geometry %1x%2 at dpr %3")
                    .arg(geometry.width())
                    .arg(geometry.height())
                    .arg(dpr);
        return false;
    }

    const int width = qRound(scaledWidth);
    const int height = qRound(scaledHeight);
    if (width <= 0 || height <= 0)
    {
        error = QStringLiteral("expected pixel size %1x%2 is invalid").arg(width).arg(height);
        return false;
    }

    expected = QSize(width, height);
    return true;
}

bool validateCapturedSize(const QImage& image, const QSize& expected, QString& error)
{
    if (image.isNull())
    {
        error = QStringLiteral("captured image is null, expected %1x%2")
                    .arg(expected.width())
                    .arg(expected.height());
        return false;
    }

    const QSize actual = image.size();
    if (qAbs(actual.width() - expected.width()) > kPixelTolerance ||
        qAbs(actual.height() - expected.height()) > kPixelTolerance)
    {
        error = QStringLiteral("captured image size %1x%2 does not match expected %3x%4 (tolerance %5px per axis)")
                    .arg(actual.width())
                    .arg(actual.height())
                    .arg(expected.width())
                    .arg(expected.height())
                    .arg(kPixelTolerance);
        return false;
    }

    return true;
}
}  // namespace

ScreenInfo ScreenInfo::fromScreen(QScreen* screen, ScreenToken token)
{
    ScreenInfo info;
    info.token = token;
    info.screen = screen;
    info.geometry = screen->geometry();
    info.devicePixelRatio = screen->devicePixelRatio();
    return info;
}

QSize expectedPixelSize(const ScreenInfo& screen)
{
    QSize expected;
    QString ignoredError;
    if (!resolveExpectedPixelSize(screen, expected, ignoredError))
        return QSize();

    return expected;
}

bool validateCaptureImage(const QImage& image, const ScreenInfo& screen, QString& error)
{
    error.clear();
    QSize expected;
    return resolveExpectedPixelSize(screen, expected, error) &&
           validateCapturedSize(image, expected, error);
}

QImage cropScreenFromVirtualDesktop(const QImage& image, const ScreenInfo& screen, QString& error)
{
    error.clear();

    QScreen* target = screen.screen;
    if (target == nullptr)
    {
        error = QStringLiteral("target screen is null");
        return QImage();
    }

    const qreal dpr = screen.devicePixelRatio;
    const QRect virtualGeometry = target->virtualGeometry();
    const QSize virtualPixels(qRound(virtualGeometry.width() * dpr),
                              qRound(virtualGeometry.height() * dpr));
    if (qAbs(image.width() - virtualPixels.width()) > kPixelTolerance ||
        qAbs(image.height() - virtualPixels.height()) > kPixelTolerance)
    {
        error = QStringLiteral("captured image %1x%2 is not the virtual desktop %3x%4")
                    .arg(image.width())
                    .arg(image.height())
                    .arg(virtualPixels.width())
                    .arg(virtualPixels.height());
        return QImage();
    }

    const QRect localGeometry = screen.geometry.translated(-virtualGeometry.topLeft());
    const QRect screenRect(qRound(localGeometry.x() * dpr),
                           qRound(localGeometry.y() * dpr),
                           qRound(localGeometry.width() * dpr),
                           qRound(localGeometry.height() * dpr));
    if (!image.rect().contains(screenRect))
    {
        error = QStringLiteral("screen rect (%1,%2 %3x%4) is outside captured image %5x%6")
                    .arg(screenRect.x())
                    .arg(screenRect.y())
                    .arg(screenRect.width())
                    .arg(screenRect.height())
                    .arg(image.width())
                    .arg(image.height());
        return QImage();
    }

    return image.copy(screenRect);
}

CaptureResult ScreenCapture::capture(const ScreenInfo& screen)
{
    CaptureResult result;

    QGuiApplication* app = qobject_cast<QGuiApplication*>(QCoreApplication::instance());
    if (app == nullptr || QThread::currentThread() != app->thread())
    {
        result.error = QStringLiteral("screen capture must be called on the GUI thread");
        return result;
    }

    if (screen.token == 0)
    {
        result.error = QStringLiteral("invalid screen token 0");
        return result;
    }

    QSize expected;
    if (!resolveExpectedPixelSize(screen, expected, result.error))
        return result;

    if (screen.screen == nullptr)
    {
        result.error = QStringLiteral("screen is null");
        return result;
    }

    // 仅 xcb 后端可提供有效逐屏 root 抓图，offscreen 返回空 pixmap
    const QString platformName = QGuiApplication::platformName();
    if (platformName != QLatin1String("xcb"))
    {
        result.error = QStringLiteral("unsupported platform '%1', only xcb is supported").arg(platformName);
        return result;
    }

    // 抓取前的尺寸与估算字节是本阶段最后一条可定位日志，内存不足时据此回溯；
    // 用 INFO 而非 DEBUG，保证默认日志级别下崩溃现场仍留有该行
    KLOG_INFO() << "capture screen" << screen.token << screen.screen->name()
                 << "expected" << expected
                 << "estimatedBytes" << qint64(expected.width()) * expected.height() * 4;

    // Qt 5.9 起 grabWindow(0) 抓取本屏 root，更早版本（QTBUG-58110）会返回整块虚拟桌面，
    // 由下方尺寸校验后的按屏裁剪兼容。显式区域参数是屏内相对坐标
    const QPixmap pixmap = screen.screen->grabWindow(0);
    if (pixmap.isNull())
    {
        result.error = QStringLiteral("grabWindow returned a null pixmap for screen token %1 (expected %2x%3)")
                           .arg(screen.token)
                           .arg(expected.width())
                           .arg(expected.height());
        return result;
    }

    QImage image = pixmap.toImage();
    if (image.isNull())
    {
        result.error = QStringLiteral("failed to convert the grabbed pixmap to an image (expected %1x%2)")
                           .arg(expected.width())
                           .arg(expected.height());
        return result;
    }

    // 旧 Qt 的 xcb grabWindow(0) 会返回整块虚拟桌面：尺寸与期望不一致先记录，再尝试按本屏裁剪；
    // 裁剪失败也记录，最终仍由下方 validateCapturedSize 判定是否可用
    if (qAbs(image.width() - expected.width()) > kPixelTolerance ||
        qAbs(image.height() - expected.height()) > kPixelTolerance)
    {
        KLOG_INFO() << "captured image size mismatch for screen token" << screen.token
                    << "actual" << image.size()
                    << "expected" << expected;

        QString cropError;
        const QImage cropped = cropScreenFromVirtualDesktop(image, screen, cropError);
        if (cropped.isNull())
        {
            KLOG_WARNING() << "crop screen from virtual desktop failed for screen token" << screen.token
                           << ":" << cropError;
        }
        else
        {
            image = cropped;
            KLOG_INFO() << "cropped screen from virtual desktop for screen token" << screen.token
                        << "size" << image.size();
        }
    }

    // 保留天然不透明的 RGB32，避免粗图和精修重复扫描原图。其余输入保留透明度供校验。
    if (image.format() != QImage::Format_RGB32)
        image = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    if (image.isNull())
    {
        result.error = QStringLiteral("failed to convert the grabbed image to ARGB32_Premultiplied");
        return result;
    }

    // 内部 DPR 固定为 1，尺寸即真实物理像素，便于后台按像素处理
    image.setDevicePixelRatio(1.0);

    KLOG_DEBUG() << "captured screen" << screen.token << "image" << image.size()
                 << "format" << image.format()
                 << "bytes" << qint64(image.bytesPerLine()) * image.height();

    if (!validateCapturedSize(image, expected, result.error))
        return result;

    result.image = image;
    return result;
}
}  // namespace ScreenSaver
}  // namespace Kiran
