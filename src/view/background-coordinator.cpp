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

#include "background-coordinator.h"

#include "background-processor.h"
#include "prefs.h"

#include <qt5-log-i.h>

#include <QElapsedTimer>
#include <QImageReader>
#include <QString>
#include <QtGlobal>

#include <utility>

namespace Kiran
{
namespace ScreenSaver
{
namespace
{
QImage readWallpaper(const QString& path)
{
    QImageReader reader(path);
    const QSize size = reader.size();
    // 按 Qt 5 每像素最多 8 字节限制原始尺寸。解码器可能在输出缩放前分配整图。
    if (size.isEmpty() || qint64(size.width()) * size.height() > kMaxWallpaperBytes / 8)
        return QImage();

    const QImage wallpaper = reader.read();
    if (qint64(wallpaper.bytesPerLine()) * wallpaper.height() > kMaxWallpaperBytes)
        return QImage();
    return wallpaper;
}

BackgroundData fixedBackground(const QImage& image,
                               bool fillWindow,
                               BackgroundTransition transition)
{
    BackgroundData background(BackgroundMode::FixedImage,
                              QImage(), image, QSize(), fillWindow);
    background.transition = transition;
    return background;
}
}  // namespace

BackgroundCoordinator::BackgroundCoordinator(Prefs* prefs,
                                             CaptureFunction capture,
                                             std::unique_ptr<BackgroundProcessor> processor,
                                             QObject* parent)
    : QObject(parent),
      m_prefs(prefs),
      m_processor(std::move(processor)),
      m_capture(std::move(capture))
{
    connect(m_processor.get(), &BackgroundProcessor::resultReady,
            this, &BackgroundCoordinator::handleBlurResult);
}

BackgroundCoordinator::~BackgroundCoordinator() = default;

void BackgroundCoordinator::forgetScreen(ScreenToken token)
{
    auto it = m_pendingRequests.find(token);
    if (it == m_pendingRequests.end())
        return;

    const quint64 requestId = it->requestId;
    m_pendingRequests.erase(it);
    m_processor->cancel(requestId);
}

void BackgroundCoordinator::clearBackgrounds()
{
    m_pendingRequests.clear();
    m_processor->cancelAllPending();
    m_staticSource = QImage();
}

BackgroundData BackgroundCoordinator::blackBackground() const
{
    QImage black(1, 1, QImage::Format_ARGB32_Premultiplied);
    black.fill(Qt::black);
    return fixedBackground(black, true, BackgroundTransition::Immediate);
}

QHash<ScreenToken, BackgroundData> BackgroundCoordinator::prepareBackgrounds(const QList<ScreenInfo>& screens)
{
    // 开启新周期清理待交付请求与在途任务
    clearBackgrounds();
    QHash<ScreenToken, BackgroundData> backgrounds;

    if (m_prefs == nullptr)
    {
        KLOG_ERROR() << "background coordinator has no preferences";
        for (const ScreenInfo& screen : screens)
            backgrounds.insert(screen.token, blackBackground());
        return backgrounds;
    }

    // 本轮复用同一份配置和壁纸，配置变更在下一次激活时生效。
    m_blurRadius = m_prefs->getDynamicBackgroundBlurRadius();
    m_downsampleFactor = m_prefs->getDynamicBackgroundDownsampleFactor();
    const bool dynamicEnabled = m_prefs->getDynamicBackgroundEnabled();
    const QString wallpaperPath = m_prefs->getLockScreenBackground();

    // 有界读取壁纸，解码前后均校验体积上限，供静态回退与静态模糊共用。
    m_staticSource = readWallpaper(wallpaperPath);
    if (m_staticSource.isNull())
        KLOG_WARNING() << "can't load bounded wallpaper:" << wallpaperPath;

    // 启动结果不决定本轮准备是否继续；同步粗图不需要 Worker 运行。
    m_processor->start();

    // 按屏同步产出初始背景（含截图/粗图）；调用方须在创建任何覆盖窗口之前完成本调用。
    for (const ScreenInfo& screen : screens)
    {
        BackgroundData background;
        if (dynamicEnabled)
            background = prepareDynamic(screen);
        if (background.rendered.isNull())
            background = prepareStaticBackground(screen.token, screen.geometry.size());
        backgrounds.insert(screen.token, background);
    }

    return backgrounds;
}

BackgroundData BackgroundCoordinator::prepareDynamic(const ScreenInfo& screen)
{
    BlurTaskSpec task;
    task.id.screenToken = screen.token;
    task.expectedPixelSize = expectedPixelSize(screen);
    task.downsampleFactor = m_downsampleFactor;
    task.radius = m_blurRadius;

    if (!m_processor->validateTask(task))
    {
        KLOG_WARNING() << "dynamic background precheck failed for screen token" << screen.token;
        return {};
    }

    CaptureResult captured = m_capture(screen);
    if (!captured.success())
    {
        KLOG_WARNING() << "capture failed for screen token" << screen.token << ":" << captured.error;
        return {};
    }

    const auto result = prepareBlur(task, std::move(captured.image), screen.geometry.size());

    // 粗图成功：立即上屏真实桌面内容，等待精修替换。
    if (!result.coarseImage.isNull())
        return fixedBackground(result.coarseImage, true,
                               BackgroundTransition::Immediate);

    // 粗图失败但精修已入队：先黑底占位，成功后从黑淡入；勿误标粗图已交付。
    if (result.fineSubmitted)
        return blackBackground();

    // 粗图与精修均不可用：回退静态壁纸。
    return {};
}

BackgroundCoordinator::PreparedBlur BackgroundCoordinator::prepareBlur(
    BlurTaskSpec task,
    QImage image,
    const QSize& targetLogicalSize)
{
    // 同屏新请求覆盖旧 requestId；迟到的旧结果在 handleBlurResult 中丢弃。
    task.id.requestId = ++m_nextRequestId;

    QElapsedTimer timer;
    timer.start();
    const BlurResult coarse = m_processor->renderCoarse(task, image);
    KLOG_INFO() << "background coarse_ready"
                << "token" << task.id.screenToken
                << "request" << task.id.requestId
                << "static" << task.staticWallpaper
                << "size" << coarse.image.size()
                << "success" << coarse.success()
                << "elapsed_ms" << timer.elapsed();
    PreparedBlur result;
    if (coarse.success())
        result.coarseImage = coarse.image;
    else
        KLOG_WARNING() << (task.staticWallpaper ? "static" : "dynamic")
                       << "coarse background failed for screen token"
                       << task.id.screenToken << ":" << coarse.error;

    result.fineSubmitted = m_processor->submit(task, std::move(image));
    if (result.fineSubmitted)
    {
        PendingRequest request;
        request.requestId = task.id.requestId;
        request.mode = task.staticWallpaper
                           ? BackgroundMode::BlurTransition
                           : BackgroundMode::FixedImage;
        request.targetLogicalSize = targetLogicalSize;
        // 仅表示同步阶段粗图可用，不表示窗口已绘制完成。
        request.coarseDelivered = coarse.success();

        m_pendingRequests.insert(task.id.screenToken, request);
    }

    return result;
}

BackgroundData BackgroundCoordinator::prepareStaticBackground(ScreenToken token,
                                                              const QSize& targetSize)
{
    forgetScreen(token);

    if (m_staticSource.isNull() ||
        !targetSize.isValid() || targetSize.isEmpty())
        return blackBackground();

    BlurTaskSpec task;
    task.id.screenToken = token;
    task.expectedPixelSize = targetSize;
    task.staticWallpaper = true;
    task.downsampleFactor = m_downsampleFactor;
    task.radius = m_blurRadius;

    const auto result = prepareBlur(task, m_staticSource, targetSize);

    return BackgroundData(BackgroundMode::BlurTransition,
                          m_staticSource, result.coarseImage, targetSize);
}

void BackgroundCoordinator::handleBlurResult(const BlurResult& result)
{
    // 无登记或 requestId 与当前不一致：视为取消/换代后的迟到结果。
    auto it = m_pendingRequests.find(result.id.screenToken);
    if (it == m_pendingRequests.end() || it->requestId != result.id.requestId)
        return;

    const PendingRequest request = *it;
    m_pendingRequests.erase(it);

    KLOG_INFO() << "background fine_arrived"
                << "token" << result.id.screenToken
                << "request" << result.id.requestId
                << "static" << (request.mode == BackgroundMode::BlurTransition)
                << "size" << result.image.size()
                << "success" << result.success();

    if (result.success())
    {
        if (request.mode == BackgroundMode::FixedImage)
        {
            // 已有粗图：直接替换；仅有黑底：从黑淡入，避免二次黑闪。
            emit backgroundReady(result.id.screenToken,
                                 fixedBackground(result.image, result.fillWindow,
                                                 request.coarseDelivered
                                                     ? BackgroundTransition::Immediate
                                                     : BackgroundTransition::FadeFromBlack));
        }
        else
        {
            // 静态精修：更新模糊层，保留原图做双层过渡。
            emit backgroundReady(result.id.screenToken,
                                 BackgroundData(BackgroundMode::BlurTransition, m_staticSource,
                                                result.image, request.targetLogicalSize));
        }
        return;
    }

    // 动态精修失败：已有粗图则保留画面；未交付粗图才回退静态。
    if (request.mode == BackgroundMode::FixedImage && !request.coarseDelivered)
    {
        const BackgroundData fallback = prepareStaticBackground(
            result.id.screenToken, request.targetLogicalSize);
        emit backgroundReady(result.id.screenToken, fallback);
    }
}
}  // namespace ScreenSaver
}  // namespace Kiran
