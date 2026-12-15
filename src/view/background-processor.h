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

#ifndef KIRAN_SCREENSAVER_SRC_VIEW_BACKGROUND_PROCESSOR_H_
#define KIRAN_SCREENSAVER_SRC_VIEW_BACKGROUND_PROCESSOR_H_

#include <QObject>

#include <functional>
#include <memory>

#include "background-types.h"

namespace Kiran
{
namespace ScreenSaver
{
// 单 Worker、单队列的有界模糊处理器。仅在 GUI 线程创建、调用和销毁，不迁移线程。
// Worker 只执行异步计算，结果通过队列连接交回 GUI 线程。
class BackgroundProcessor : public QObject
{
    Q_OBJECT
public:
    // 任务与图像资源上限；默认值兼顾锁屏内存与提交吞吐。
    struct Limits
    {
        int maxOutstanding;      // 在途任务上限（排队 + 执行 + 待消费）
        qint64 maxImagePixels;   // 单图像素上限（宽×高，含预检容差）
        int maxImageDimension;   // 单边像素上限；动态预检含 ±1，8192 实际最多到 8191
        int maxBlurRadius;       // 模糊半径防御上限，与 Prefs 产品范围解耦
        Limits(int outstanding = 4,
               qint64 pixels = 9000000,
               int dimension = 8192,
               int blurRadius = 100)
            : maxOutstanding(outstanding),
              maxImagePixels(pixels),
              maxImageDimension(dimension),
              maxBlurRadius(blurRadius)
        {
        }
    };

    // 图像处理失败以空图返回。
    using BlurFunction = std::function<QImage(const QImage&, int)>;

public:
    explicit BackgroundProcessor(QObject* parent = nullptr);
    BackgroundProcessor(const Limits& limits, BlurFunction blur,
                        QObject* parent = nullptr);
    ~BackgroundProcessor() override;

    // 首次启动 Worker；重复调用幂等，停止后不可重启。
    bool start();
    // 终止 Worker、清空排队任务并等待线程退出；仅用于对象销毁。
    void stop();

    // 截图前预检：校验参数与尺寸上限，不检查 Worker 启动状态和在途额度。
    bool validateTask(const BlurTaskSpec& spec) const;

    // 同步粗采样：GUI 线程按 kCoarseDownsampleFactor 缩小后模糊，供精修前先上屏。
    // 不启动/不等待 Worker，不投递 resultReady；返回 id 与 fine 相同，fillWindow 恒为 true。
    BlurResult renderCoarse(const BlurTaskSpec& fine, const QImage& image) const;

    // 入队异步精修；校验输入、额度与 Worker 状态，成功后 outstandingCount 加一。
    bool submit(const BlurTaskSpec& spec, QImage image);

    // 取消仍在队列中的指定请求；已在执行的任务不受影响。
    void cancel(quint64 requestId);
    // 取消全部仍在队列中的请求；已在执行的任务不受影响。
    void cancelAllPending();

    // 仅 GUI 线程读取，包含排队、执行中及尚未完成交付的任务。
    int outstandingCount() const;

signals:
    // 异步任务完成（成功或失败）后投递到创建线程。
    void resultReady(const Kiran::ScreenSaver::BlurResult& result);

private:
    class Worker;

private:
    bool canProcess() const;
    void dispatchResult(const BlurResult& result);

private:
    const Limits m_limits;
    BlurFunction m_blur;
    std::unique_ptr<Worker> m_worker;
    // 仅 GUI 线程读写，Worker 不访问。入队后占用额度，直到排队任务取消或结果交付完成。
    // stop() 使全部任务失效并清零。
    int m_outstandingCount = 0;
};
}  // namespace ScreenSaver
}  // namespace Kiran

#endif  // KIRAN_SCREENSAVER_SRC_VIEW_BACKGROUND_PROCESSOR_H_
