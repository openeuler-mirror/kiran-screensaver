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

#include "background-processor.h"
#include "static-background.h"

#include <QImage>
#include <QMutex>
#include <QMutexLocker>
#include <QPainter>
#include <QQueue>
#include <QThread>
#include <QWaitCondition>
#include <QWidget>
#include <QtMath>

#include <qt5-log-i.h>

#include <algorithm>
#include <cstring>
#include <limits>

QT_BEGIN_NAMESPACE
// Qt Widgets 内部模糊实现；工作线程使用扩边后的图像，边距为模糊半径的两倍。
Q_WIDGETS_EXPORT void qt_blurImage(QPainter* p, QImage& blurImage, qreal radius,
                                   bool quality, bool alphaOnly, int transposed = 0);
QT_END_NAMESPACE

namespace Kiran
{
namespace ScreenSaver
{
namespace
{
const int kPixelTolerance = 1;
const int kMaxDownsampleFactor = 8;

struct WorkItem
{
    BlurTaskSpec spec;
    QImage image;
};

enum class BlurStage
{
    Coarse,
    Fine
};

int effectiveDownsampleFactor(const BlurTaskSpec& spec, BlurStage stage)
{
    return stage == BlurStage::Coarse
               ? kCoarseDownsampleFactor
               : spec.downsampleFactor;
}

int workBlurRadius(int radius, int downsampleFactor)
{
    if (radius <= 1 || downsampleFactor <= 1)
        return radius;

    return qMax(1, qRound(qreal(radius) / downsampleFactor));
}

bool isSupported32BitFormat(QImage::Format format)
{
    return format == QImage::Format_ARGB32_Premultiplied ||
           format == QImage::Format_ARGB32 ||
           format == QImage::Format_RGB32;
}

bool hasOpaqueAlpha(const QImage& image)
{
    if (image.format() == QImage::Format_RGB32)
        return true;

    for (int y = 0; y < image.height(); ++y)
    {
        const QRgb* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x)
        {
            if (qAlpha(line[x]) != 255)
                return false;
        }
    }
    return true;
}

bool validateBlurOutput(QImage& output, const QSize& workSize, QString& error)
{
    if (output.isNull())
    {
        error = QStringLiteral("blur returned a null image");
        return false;
    }

    if (output.size() != workSize || !isSupported32BitFormat(output.format()))
    {
        error = QStringLiteral("blur returned invalid size or format: %1x%2, format %3")
                    .arg(output.width())
                    .arg(output.height())
                    .arg(static_cast<int>(output.format()));
        return false;
    }

    if (!hasOpaqueAlpha(output))
    {
        error = QStringLiteral("blur output is not fully opaque");
        return false;
    }

    output = output.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    if (output.isNull())
    {
        error = QStringLiteral("failed to convert blur output to ARGB32_Premultiplied");
        return false;
    }

    output.setDevicePixelRatio(1.0);
    return true;
}

// 边缘复制扩展 2×radius，调用 Qt 现有模糊实现，再裁剪回原物理尺寸。
QImage blurOpaque(const QImage& sourceImage, int radius)
{
    // submit/normalizeImage 已将任务输入归一化为独立 32 位缓冲。
    // 此处只读取输入，qt_blurImage 修改的是扩边图，因此不需要再次整图转换或 detach。
    if (sourceImage.isNull() || radius <= 0 ||
        sourceImage.format() != QImage::Format_ARGB32_Premultiplied)
        return QImage();

    const QImage& source = sourceImage;

    const qint64 margin64 = 2LL * radius;
    const qint64 extendedWidth64 = qint64(source.width()) + 2 * margin64;
    const qint64 extendedHeight64 = qint64(source.height()) + 2 * margin64;
    if (margin64 <= 0 ||
        extendedWidth64 <= 0 || extendedHeight64 <= 0 ||
        extendedWidth64 > std::numeric_limits<int>::max() ||
        extendedHeight64 > std::numeric_limits<int>::max())
    {
        return QImage();
    }

    // 单轴先收敛到 int，再计算乘积，避免异常半径触发有符号溢出。
    const qint64 extendedPixels = extendedWidth64 * extendedHeight64;
    if (extendedPixels > std::numeric_limits<int>::max() / 4)
        return QImage();

    const int margin = static_cast<int>(margin64);
    const int width = source.width();
    const int height = source.height();
    QImage extended(static_cast<int>(extendedWidth64),
                    static_cast<int>(extendedHeight64),
                    QImage::Format_ARGB32_Premultiplied);
    if (extended.isNull())
        return QImage();

    // 中间行的原始区域和左右扩边一次写满，随后复制首尾行覆盖上下边及四角。
    for (int y = 0; y < height; ++y)
    {
        const QRgb* sourceLine = reinterpret_cast<const QRgb*>(source.constScanLine(y));
        QRgb* extendedLine = reinterpret_cast<QRgb*>(extended.scanLine(y + margin));
        std::fill_n(extendedLine, margin, sourceLine[0]);
        std::memcpy(extendedLine + margin, sourceLine, static_cast<size_t>(width) * 4);
        std::fill_n(extendedLine + margin + width, margin, sourceLine[width - 1]);
    }

    // 上下两侧直接复制扩边后的整行，四角随行复制；避免逐像素重复获取扫描线。
    const size_t rowBytes = static_cast<size_t>(extended.width()) * 4;
    const uchar* top = extended.constScanLine(margin);
    const uchar* bottom = extended.constScanLine(margin + height - 1);
    for (int y = 0; y < margin; ++y)
    {
        std::memcpy(extended.scanLine(y), top, rowBytes);
        std::memcpy(extended.scanLine(margin + height + y), bottom, rowBytes);
    }

    QImage canvas(extended.size(), QImage::Format_ARGB32_Premultiplied);
    if (canvas.isNull())
        return QImage();
    canvas.fill(Qt::black);

    QPainter painter(&canvas);
    if (!painter.isActive())
        return QImage();

    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    qt_blurImage(&painter, extended, radius, true, false);
    painter.end();

    QImage cropped = canvas.copy(margin, margin, width, height);
    if (cropped.isNull())
        return QImage();

    return cropped;
}
QString taskSpecError(const BlurTaskSpec& spec,
                      const BackgroundProcessor::Limits& limits,
                      BlurStage stage)
{
    if (spec.radius < 1 || spec.radius > limits.maxBlurRadius)
        return QStringLiteral("invalid blur radius %1").arg(spec.radius);

    if (stage == BlurStage::Fine &&
        (spec.downsampleFactor < 1 || spec.downsampleFactor > kMaxDownsampleFactor))
        return QStringLiteral("invalid downsample factor %1").arg(spec.downsampleFactor);

    if (spec.expectedPixelSize.isEmpty())
        return QStringLiteral("invalid expected image size");

    // 壁纸直接生成工作图。动态截图在降采样前已分配，预检保留 ±1px 容差。
    const int factor = effectiveDownsampleFactor(spec, stage);
    const QSize size = spec.staticWallpaper ? workPixelSize(spec.expectedPixelSize, factor)
                                            : spec.expectedPixelSize;
    const int tolerance = spec.staticWallpaper ? 0 : kPixelTolerance;
    const qint64 width = qint64(size.width()) + tolerance;
    const qint64 height = qint64(size.height()) + tolerance;
    if (width > limits.maxImageDimension || height > limits.maxImageDimension)
    {
        return QStringLiteral("image size %1x%2 exceeds dimension limit %3")
                    .arg(width)
                    .arg(height)
                    .arg(limits.maxImageDimension);
    }

    const qint64 pixels = width * height;
    if (pixels > limits.maxImagePixels)
    {
        return QStringLiteral("image size %1x%2 has %3 pixels, limit %4")
                    .arg(width)
                    .arg(height)
                    .arg(pixels)
                    .arg(limits.maxImagePixels);
    }

    return QString();
}

bool validateInputImage(const BlurTaskSpec& spec,
                        const QImage& image,
                        const BackgroundProcessor::Limits& limits,
                        BlurStage stage,
                        QString& error)
{
    if (image.isNull())
    {
        error = QStringLiteral("submitted image is null");
        return false;
    }

    error = taskSpecError(spec, limits, stage);
    if (!error.isEmpty())
        return false;

    if (spec.staticWallpaper)
    {
        if (qint64(image.bytesPerLine()) * image.height() <= kMaxWallpaperBytes)
            return true;
        error = QStringLiteral("wallpaper source exceeds the decoded byte limit");
        return false;
    }

    const QSize expected = spec.expectedPixelSize;
    if (qAbs(qint64(image.width()) - expected.width()) > kPixelTolerance ||
        qAbs(qint64(image.height()) - expected.height()) > kPixelTolerance)
    {
        error = QStringLiteral("actual image size %1x%2 does not match expected %3x%4")
                    .arg(image.width()).arg(image.height()).arg(expected.width()).arg(expected.height());
        return false;
    }

    if (!isSupported32BitFormat(image.format()))
    {
        error = QStringLiteral("submitted image format %1 is not a supported 32-bit format")
                    .arg(static_cast<int>(image.format()));
        return false;
    }

    if (image.bytesPerLine() < qint64(image.width()) * 4 || image.constBits() == nullptr)
    {
        error = QStringLiteral("submitted image has invalid byte stride");
        return false;
    }

    const qreal dpr = image.devicePixelRatio();
    if (!qIsFinite(dpr) || dpr <= 0.0)
    {
        error = QStringLiteral("submitted image has invalid device pixel ratio");
        return false;
    }

    return true;
}

// 调用方已按阶段校验任务参数和图像元数据，采样前仍需检查像素内容。
BlurResult processImage(const BlurTaskSpec& spec, QImage image,
                        const BackgroundProcessor::BlurFunction& blur,
                        BlurStage stage)
{
    BlurResult result;
    result.id = spec.id;
    const int factor = effectiveDownsampleFactor(spec, stage);
    result.fillWindow = factor > 1;

    if (!blur)
    {
        result.error = QStringLiteral("blur function is not configured");
        return result;
    }

    // 最近邻采样可能跳过透明像素，截图须在采样前检查；透明壁纸按黑底合成。
    if (!spec.staticWallpaper && !hasOpaqueAlpha(image))
    {
        result.error = QStringLiteral("submitted image is not fully opaque");
        return result;
    }

    const QSize targetSize = spec.staticWallpaper ? spec.expectedPixelSize : image.size();
    const QSize workSize = workPixelSize(targetSize, factor);
    const auto sampling = stage == BlurStage::Coarse
                              ? Qt::FastTransformation
                              : Qt::SmoothTransformation;
    QImage work;
    if (spec.staticWallpaper)
        work = sampleWallpaperCover(image, targetSize, workSize, sampling);
    else
        work = image.scaled(workSize, Qt::IgnoreAspectRatio, sampling);

    image = QImage();
    work = work.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    if (work.isNull())
    {
        result.error = QStringLiteral("failed to prepare the blur image");
        return result;
    }

    work.detach();
    work.setDevicePixelRatio(1.0);
    result.image = blur(work, workBlurRadius(spec.radius, factor));
    work = QImage();
    if (!validateBlurOutput(result.image, workSize, result.error))
        result.image = QImage();

    return result;
}
}  // namespace

// Worker 不暴露到公开头文件，仅通过 queued signal 把结果交回 GUI 线程。
class BackgroundProcessor::Worker : public QThread
{
    Q_OBJECT
public:
    explicit Worker(BlurFunction blur)
        : m_blur(std::move(blur))
    {
    }

    bool enqueue(WorkItem item)
    {
        QMutexLocker locker(&m_mutex);
        if (m_stopping || !isRunning())
            return false;

        m_queue.enqueue(std::move(item));
        m_condition.wakeOne();
        return true;
    }

    bool cancel(quint64 requestId)
    {
        // 在途 requestId 由调用方保证唯一，命中首个排队任务即可取消。
        QMutexLocker locker(&m_mutex);
        for (int index = 0; index < m_queue.size(); ++index)
        {
            if (m_queue.at(index).spec.id.requestId == requestId)
            {
                m_queue.removeAt(index);
                return true;
            }
        }
        return false;
    }

    int cancelAllPending()
    {
        QMutexLocker locker(&m_mutex);
        const int removed = m_queue.size();
        m_queue.clear();
        return removed;
    }

    bool isStopping() const
    {
        QMutexLocker locker(&m_mutex);
        return m_stopping;
    }

    void shutdown()
    {
        {
            QMutexLocker locker(&m_mutex);
            m_stopping = true;
            m_queue.clear();
            m_condition.wakeAll();
        }
        wait();
    }

signals:
    void resultComputed(const Kiran::ScreenSaver::BlurResult& result);

protected:
    void run() override
    {
        for (;;)
        {
            WorkItem item;
            {
                QMutexLocker locker(&m_mutex);
                while (!m_stopping &&
                       m_queue.isEmpty())
                {
                    m_condition.wait(&m_mutex);
                }

                if (m_stopping)
                    break;

                item = m_queue.dequeue();
            }

            const BlurResult result = processImage(item.spec, std::move(item.image),
                                                   m_blur, BlurStage::Fine);
            // 允许单 Worker 在停止期间额外投递至多一个结果，dispatchResult 会丢弃它。
            // 事件持有的图像引用随事件消费或接收对象销毁而释放。
            emit resultComputed(result);
        }
    }

private:
    mutable QMutex m_mutex;
    QWaitCondition m_condition;
    QQueue<WorkItem> m_queue;
    bool m_stopping = false;
    BlurFunction m_blur;
};

BackgroundProcessor::BackgroundProcessor(QObject* parent)
    : BackgroundProcessor(Limits(), &blurOpaque, parent)
{
}

BackgroundProcessor::BackgroundProcessor(const Limits& limits,
                                         BlurFunction blur,
                                         QObject* parent)
    : QObject(parent),
      m_limits(limits),
      m_blur(std::move(blur)),
      m_worker(new Worker(m_blur))
{
    qRegisterMetaType<BlurResult>("Kiran::ScreenSaver::BlurResult");
    connect(m_worker.get(), &Worker::resultComputed,
            this, &BackgroundProcessor::dispatchResult,
            Qt::QueuedConnection);
}

BackgroundProcessor::~BackgroundProcessor()
{
    stop();
}

bool BackgroundProcessor::start()
{
    if (!canProcess())
        return false;

    m_worker->start();
    return m_worker->isRunning();
}

void BackgroundProcessor::stop()
{
    m_worker->shutdown();

    // 排队、运行中及尚未消费的结果均随终止失效，不再作为可用额度。
    m_outstandingCount = 0;
}

bool BackgroundProcessor::validateTask(const BlurTaskSpec& spec) const
{
    return canProcess() && taskSpecError(spec, m_limits, BlurStage::Fine).isEmpty();
}

bool BackgroundProcessor::submit(const BlurTaskSpec& spec, QImage image)
{
    if (!canProcess() || m_outstandingCount >= m_limits.maxOutstanding)
        return false;

    const QSize queuedSize = image.size();
    const qint64 queuedBytes = qint64(image.bytesPerLine()) * image.height();
    QString error;
    if (!validateInputImage(spec, image, m_limits, BlurStage::Fine, error))
    {
        KLOG_WARNING() << "reject background task" << spec.id.screenToken << error
                       << "bytes" << queuedBytes
                       << "outstanding" << m_outstandingCount;
        return false;
    }

    if (!m_worker->enqueue(WorkItem{spec, std::move(image)}))
    {
        KLOG_WARNING() << "reject background task" << spec.id.screenToken << "processor is not running";
        return false;
    }

    // 成功入队后立即更新 GUI 在途计数。
    ++m_outstandingCount;
    KLOG_DEBUG() << "queue background task" << spec.id.screenToken << queuedSize
                 << "bytes" << queuedBytes
                 << "outstanding" << m_outstandingCount;

    return true;
}

void BackgroundProcessor::cancel(quint64 requestId)
{
    if (m_worker->cancel(requestId))
        --m_outstandingCount;
}

void BackgroundProcessor::cancelAllPending()
{
    m_outstandingCount -= m_worker->cancelAllPending();
}

int BackgroundProcessor::outstandingCount() const
{
    return m_outstandingCount;
}

bool BackgroundProcessor::canProcess() const
{
    return m_limits.maxOutstanding > 0 &&
           m_limits.maxImagePixels > 0 &&
           m_limits.maxImageDimension > 0 &&
           m_limits.maxBlurRadius > 0 &&
           !m_worker->isStopping();
}

BlurResult BackgroundProcessor::renderCoarse(const BlurTaskSpec& fine,
                                             const QImage& image) const
{
    BlurResult result;
    result.id = fine.id;
    result.fillWindow = true;

    if (!canProcess())
    {
        result.error = QStringLiteral("coarse rendering is not available");
        return result;
    }

    if (!validateInputImage(fine, image, m_limits, BlurStage::Coarse, result.error))
        return result;

    return processImage(fine, image, m_blur, BlurStage::Coarse);
}

void BackgroundProcessor::dispatchResult(const BlurResult& result)
{
    if (m_worker->isStopping())
        return;

    // 同步投递期间额度尚未释放，避免回调重入时超额提交。
    emit resultReady(result);
    if (m_outstandingCount > 0)
        --m_outstandingCount;
}
}  // namespace ScreenSaver
}  // namespace Kiran

#include "background-processor.moc"
