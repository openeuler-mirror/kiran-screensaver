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

#ifndef KIRAN_SCREENSAVER_SRC_VIEW_BACKGROUND_COORDINATOR_H_
#define KIRAN_SCREENSAVER_SRC_VIEW_BACKGROUND_COORDINATOR_H_

#include <QHash>
#include <QImage>
#include <QList>
#include <QObject>
#include <memory>

#include "background-types.h"
#include "screen-capture.h"

namespace Kiran
{
namespace ScreenSaver
{
class BackgroundProcessor;
class Prefs;

// 读取本轮背景配置、组织静动态任务并按屏交付结果，不感知 Window。
class BackgroundCoordinator : public QObject
{
    Q_OBJECT
public:
    // prefs 仅借用，生命周期由调用方保证；capture 与 processor 必须非空，processor 由本对象接管。
    BackgroundCoordinator(Prefs* prefs,
                          CaptureFunction capture,
                          std::unique_ptr<BackgroundProcessor> processor,
                          QObject* parent = nullptr);
    ~BackgroundCoordinator() override;

    // 建立新周期并返回各屏初始背景；截图必须早于覆盖窗口创建。
    // 返回值可能是动态粗图、静态壁纸或黑底；异步精修/静态模糊经 backgroundReady 交付。
    QHash<ScreenToken, BackgroundData> prepareBackgrounds(const QList<ScreenInfo>& screens);
    // 热插拔或目标尺寸变化：使用本轮原图准备静态背景，不重新截图。
    BackgroundData prepareStaticBackground(ScreenToken token, const QSize& targetSize);

    // 结束当前周期：取消排队任务，忽略迟到结果并释放本轮壁纸原图。
    void clearBackgrounds();
    // 注销单屏待交付请求并取消对应在途任务。
    void forgetScreen(ScreenToken token);

signals:
    // 异步精修或静态模糊完成后按屏交付可上屏背景。
    void backgroundReady(ScreenToken token, const BackgroundData& background);

private:
    // 按屏登记的在途精修请求；requestId 用于丢弃迟到结果。
    struct PendingRequest
    {
        quint64 requestId = 0;
        BackgroundMode mode = BackgroundMode::BlurTransition;  // FixedImage=动态，BlurTransition=静态
        QSize targetLogicalSize;  // 静态精修交付与失败回退时使用
        // 同步阶段是否已向调用方交付粗图；决定精修过渡与失败是否回退静态
        bool coarseDelivered = false;
    };

    // prepareBlur 的同步产出：可空粗图 + 精修是否已入队。
    struct PreparedBlur
    {
        QImage coarseImage;
        bool fineSubmitted = false;
    };

private:
    // 动态准备失败时返回空背景，由周期入口统一回退静态壁纸。
    BackgroundData prepareDynamic(const ScreenInfo& screen);
    PreparedBlur prepareBlur(BlurTaskSpec task, QImage image,
                             const QSize& targetLogicalSize);
    void handleBlurResult(const BlurResult& result);
    BackgroundData blackBackground() const;

private:
    Prefs* m_prefs = nullptr;
    std::unique_ptr<BackgroundProcessor> m_processor;
    CaptureFunction m_capture;
    QImage m_staticSource;
    int m_blurRadius = 35;
    int m_downsampleFactor = 4;
    QHash<ScreenToken, PendingRequest> m_pendingRequests;
    quint64 m_nextRequestId = 0;
};
}  // namespace ScreenSaver
}  // namespace Kiran

#endif  // KIRAN_SCREENSAVER_SRC_VIEW_BACKGROUND_COORDINATOR_H_
