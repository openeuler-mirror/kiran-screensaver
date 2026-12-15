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

#ifndef KIRAN_SCREENSAVER_SRC_VIEW_BACKGROUND_TYPES_H_
#define KIRAN_SCREENSAVER_SRC_VIEW_BACKGROUND_TYPES_H_

#include <QImage>
#include <QMetaType>
#include <QSize>
#include <QString>
#include <QtGlobal>

namespace Kiran
{
namespace ScreenSaver
{
// 屏幕令牌，0 表示无效，进程内单调分配
using ScreenToken = quint64;

// 固定图替换时的过渡意图：首次上屏沿用既有从黑淡入；粗图->精图直接替换，避免黑闪。
enum class BackgroundTransition
{
    FadeFromBlack,
    Immediate
};

// Window 消费的统一背景数据。固定图只能由已完成的模糊任务产生。
enum class BackgroundMode
{
    BlurTransition,
    FixedImage
};

struct BackgroundData
{
    BackgroundMode mode = BackgroundMode::BlurTransition;
    // 静态策略的原始壁纸；固定图模式为空
    QImage source;
    // 静态模糊层（可空）或已完成的动态固定图
    QImage rendered;
    // 静态层对应的目标逻辑尺寸；固定图模式不使用
    QSize targetLogicalSize;
    // 动态降采样结果直接铺满窗口，避免再生成目标分辨率缓冲
    bool fillWindow = false;
    // 固定图之间替换时的过渡；默认保持既有从黑淡入
    BackgroundTransition transition = BackgroundTransition::FadeFromBlack;

    const QImage& baseImage() const
    {
        return mode == BackgroundMode::FixedImage ? rendered : source;
    }

    BackgroundData() = default;
    BackgroundData(BackgroundMode mode, const QImage& source, const QImage& rendered,
                   const QSize& targetLogicalSize = QSize(), bool fillWindow = false)
        : mode(mode),
          source(source),
          rendered(rendered),
          targetLogicalSize(targetLogicalSize),
          fillWindow(fillWindow)
    {
    }
};

// 粗采样倍率：异步精修前由 GUI 线程同步生成首帧背景时使用。
// 粗图宽高为目标分辨率的 1/16，模糊半径按同倍率换算；固定的编译期常量，不进入配置。
constexpr int kCoarseDownsampleFactor = 16;
// 壁纸解码后像素缓冲上限
constexpr qint64 kMaxWallpaperBytes = 128LL * 1024 * 1024;

inline QSize workPixelSize(const QSize& sourceSize, int downsampleFactor)
{
    if (sourceSize.isEmpty() || downsampleFactor <= 1)
        return sourceSize;

    return QSize(qMax(1, sourceSize.width() / downsampleFactor),
                 qMax(1, sourceSize.height() / downsampleFactor));
}

// 调用方保证同一 Processor 的在途请求编号唯一。Processor 原样返回标识，按编号取消任务。
struct BackgroundTaskId
{
    ScreenToken screenToken = 0;
    quint64 requestId = 0;
};

// 一次模糊任务的输入描述，由 GUI 线程在提交前填写
struct BlurTaskSpec
{
    BackgroundTaskId id;
    // 截图的预期物理尺寸，或壁纸的输出尺寸。
    QSize expectedPixelSize;
    bool staticWallpaper = false;
    // 输入宽高的工作倍率；1 表示原分辨率，4 表示宽高各缩小到 1/4。
    // 缩放由 Processor 在工作线程完成，GUI 线程不增加图像处理负担。
    int downsampleFactor = 1;
    // 0 表示未设置，调用方必须显式赋值；有效范围由 Prefs 提供（初始 35，1–100）。
    // validateTask()/submit() 必须拒绝 radius <= 0。
    int radius = 0;
};

// 模糊任务结果。成功图应已模糊且不透明，但 success() 只表示“有图像且无错误”，
// 不校验 Alpha、图像格式或模糊效果，这些由生产者保证。
struct BlurResult
{
    BackgroundTaskId id;
    QImage image;
    QString error;
    // 成功结果来自降采样工作图，显示时应直接缩放到窗口
    bool fillWindow = false;

    bool success() const { return !image.isNull() && error.isEmpty(); }
};

}  // namespace ScreenSaver
}  // namespace Kiran

Q_DECLARE_METATYPE(Kiran::ScreenSaver::BackgroundData)
Q_DECLARE_METATYPE(Kiran::ScreenSaver::BlurResult)

#endif  // KIRAN_SCREENSAVER_SRC_VIEW_BACKGROUND_TYPES_H_
