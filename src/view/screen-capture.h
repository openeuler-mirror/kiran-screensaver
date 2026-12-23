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

#ifndef KIRAN_SCREENSAVER_SRC_VIEW_SCREEN_CAPTURE_H_
#define KIRAN_SCREENSAVER_SRC_VIEW_SCREEN_CAPTURE_H_

#include <QImage>
#include <QRect>
#include <QSize>
#include <QString>

#include <functional>

#include "background-types.h"

QT_BEGIN_NAMESPACE
class QScreen;
QT_END_NAMESPACE

namespace Kiran
{
namespace ScreenSaver
{
// 屏幕登记期间借用 QScreen，注销时失效。只在 GUI 线程读取，不随模糊任务入队。
struct ScreenInfo
{
    ScreenToken token = 0;
    QScreen* screen = nullptr;
    QRect geometry;
    qreal devicePixelRatio = 1.0;

    static ScreenInfo fromScreen(QScreen* screen, ScreenToken token);
};

struct CaptureResult
{
    QImage image;
    QString error;

    bool success() const { return !image.isNull() && error.isEmpty(); }
};

// 按逻辑几何与 DPR 计算期望物理尺寸；参数非法（含溢出）时返回无效 QSize
QSize expectedPixelSize(const ScreenInfo& screen);

// 校验截图是否对应该屏：参数合法、图像非空、物理尺寸单轴误差不超过 1px
bool validateCaptureImage(const QImage& image, const ScreenInfo& screen, QString& error);

// 旧 Qt（QTBUG-58110）的 xcb QScreen::grabWindow(0) 会返回整块虚拟桌面而非本屏：
// 仅当 image 是整桌面抓图时按本屏矩形裁剪并返回本屏图像；不满足条件返回空图并在 error 说明原因
QImage cropScreenFromVirtualDesktop(const QImage& image, const ScreenInfo& screen, QString& error);

// 截图接口，仅允许在 GUI 线程同步调用；调用方保证传入当前有效的屏幕快照
class ScreenCapture
{
public:
    static CaptureResult capture(const ScreenInfo& screen);
};

using CaptureFunction = std::function<CaptureResult(const ScreenInfo&)>;
}  // namespace ScreenSaver
}  // namespace Kiran

#endif  // KIRAN_SCREENSAVER_SRC_VIEW_SCREEN_CAPTURE_H_
