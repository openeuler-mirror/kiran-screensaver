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

#include "static-background.h"

#include "background-types.h"

#include <QPainter>
#include <QtMath>

#include <cmath>
#include <limits>

namespace Kiran
{
namespace ScreenSaver
{
namespace
{
QSizeF coverDimensions(const QSize& source, const QSize& target)
{
    const qreal scale = qMax(qreal(target.width()) / source.width(),
                             qreal(target.height()) / source.height());
    return QSizeF(qMax(qreal(target.width()), qreal(std::floor(source.width() * scale + 0.5))),
                  qMax(qreal(target.height()), qreal(std::floor(source.height() * scale + 0.5))));
}
}  // namespace

QImage sampleWallpaperCover(const QImage& source, const QSize& target, const QSize& output,
                           Qt::TransformationMode sampling)
{
    if (source.isNull() || target.isEmpty() || output.isEmpty() ||
        qint64(output.width()) > kMaxWallpaperBytes / 4 / output.height())
        return QImage();

    const QSizeF covered = coverDimensions(source.size(), target);
    const QSizeF visible(source.width() * qreal(target.width()) / covered.width(),
                         source.height() * qreal(target.height()) / covered.height());
    const QRectF area((source.width() - visible.width()) / 2.0,
                      (source.height() - visible.height()) / 2.0,
                      visible.width(), visible.height());

    QImage image(output, QImage::Format_ARGB32_Premultiplied);
    if (image.isNull())
        return QImage();

    image.fill(Qt::black);
    QPainter painter(&image);
    if (!painter.isActive())
        return QImage();

    painter.setRenderHint(QPainter::SmoothPixmapTransform, sampling == Qt::SmoothTransformation);
    painter.drawImage(QRectF(QPointF(), QSizeF(output)), source, area);
    painter.end();
    return image;
}

QImage coverScale(const QImage& source, const QSize& targetLogicalSize, qreal outputDpr)
{
    if (source.isNull() || targetLogicalSize.isEmpty() || !qIsFinite(outputDpr) || outputDpr <= 0 ||
        targetLogicalSize.width() * outputDpr > std::numeric_limits<int>::max() - 1 ||
        targetLogicalSize.height() * outputDpr > std::numeric_limits<int>::max() - 1)
        return QImage();

    const QSize target(qCeil(targetLogicalSize.width() * outputDpr),
                       qCeil(targetLogicalSize.height() * outputDpr));
    const QSizeF covered = coverDimensions(source.size(), target);
    const int bytesPerPixel = qMax(4, (source.depth() + 7) / 8);
    QImage scaled;
    if (covered.width() * covered.height() > kMaxWallpaperBytes / bytesPerPixel)
    {
        // 避免为屏幕外的区域分配像素，尤其是宽高比悬殊或高位深的壁纸。
        scaled = sampleWallpaperCover(source, target, target, Qt::SmoothTransformation);
    }
    else
    {
        const QSize scaledSize = covered.toSize();
        if (scaledSize == source.size() && qFuzzyCompare(source.devicePixelRatio(), outputDpr))
            return source;

        scaled = source.scaled(scaledSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }

    if (!scaled.isNull())
        scaled.setDevicePixelRatio(outputDpr);
    return scaled;
}

}  // namespace ScreenSaver
}  // namespace Kiran
