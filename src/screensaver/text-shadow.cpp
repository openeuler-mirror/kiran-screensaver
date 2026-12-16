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

#include "text-shadow.h"

#include <QColor>
#include <QWidget>

#include "graphics-glow-effect.h"
#include "qt5-log-i.h"

namespace Kiran
{
namespace ScreenSaver
{
namespace
{
// 基线实测冻结参数；draw() 未实现 X/Y 位移，偏移保持 0 以免扩大无效绘制区
constexpr qreal kShadowDistance = 2.0;
constexpr qreal kShadowBlurRadius = 6.0;
constexpr int kShadowAlpha = 160;
}  // namespace

void installTextShadow(QWidget *target)
{
    if (!target)
    {
        return;
    }

    // 已有 Effect（如透明度动画）时不静默替换，记录目标与类型便于排查
    if (QGraphicsEffect *existing = target->graphicsEffect())
    {
        KLOG_DEBUG() << "skip text shadow, existing effect:"
                     << target->metaObject()->className()
                     << target->objectName()
                     << existing->metaObject()->className();
        return;
    }

    auto *effect = new GraphicsGlowEffect(target);
    effect->setXOffset(0);
    effect->setYOffset(0);
    effect->setDistance(kShadowDistance);
    effect->setBlurRadius(kShadowBlurRadius);
    effect->setColor(QColor(0, 0, 0, kShadowAlpha));
    target->setGraphicsEffect(effect);
}
}  // namespace ScreenSaver
}  // namespace Kiran
