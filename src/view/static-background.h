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

#ifndef KIRAN_SCREENSAVER_SRC_VIEW_STATIC_BACKGROUND_H_
#define KIRAN_SCREENSAVER_SRC_VIEW_STATIC_BACKGROUND_H_

#include <QImage>
#include <QSize>
namespace Kiran
{
namespace ScreenSaver
{
// 直接把居中可见区域采样到输出分辨率，透明像素以黑底合成。
QImage sampleWallpaperCover(const QImage& source, const QSize& targetSize, const QSize& outputSize,
                           Qt::TransformationMode sampling);

// 静态背景的公共 cover 几何：按目标逻辑尺寸与输出 DPR 计算物理尺寸后等比覆盖
QImage coverScale(const QImage& source, const QSize& targetLogicalSize, qreal outputDpr);

}  // namespace ScreenSaver
}  // namespace Kiran

#endif  // KIRAN_SCREENSAVER_SRC_VIEW_STATIC_BACKGROUND_H_
