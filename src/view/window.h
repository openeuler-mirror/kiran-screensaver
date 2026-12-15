/**
 * Copyright (c) 2020 ~ 2021 KylinSec Co., Ltd.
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

#ifndef KIRAN_SCREENSAVER_SRC_VIEW_WINDOW_H_
#define KIRAN_SCREENSAVER_SRC_VIEW_WINDOW_H_

#include <QPointer>
#include <QScreen>
#include <QTimer>
#include <QWidget>

#include "background-types.h"

class QPropertyAnimation;
class QPainter;
class QTimer;
class QVariantAnimation;
namespace Kiran
{
namespace ScreenSaver
{
class ScreenSaver;
class Window : public QWidget
{
    Q_OBJECT
    Q_PROPERTY(qreal blurOpacity READ blurOpacity WRITE setBlurOpacity)
public:
    explicit Window(bool enableAnimation,
                    QScreen* screen = nullptr);
    ~Window() override;

    BackgroundMode backgroundMode() const;

    // 背景模糊
    qreal blurOpacity();
    void setBlurOpacity(qreal blurOpacity);

    void setBlurBackground(bool blur);
    bool getBlurBackground();

    // 设置绑定屏幕
    void setScreen(QScreen* screen);

    // 统一消费背景数据；静态更新与回退均由 Coordinator 选择。
    void applyBackground(const BackgroundData& background);

    void raiseDelay();
signals:
    void mouseEnter();

private:
    void adjustBackground(const QSize& targetSize);
    void stopBlurAnimation();
    void stopBackgroundFade();
    void drawBackgroundImage(QPainter& painter) const;
    void handleScreenGeometryChanged(const QRect& geometry);

protected:
    void resizeEvent(QResizeEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void enterEvent(QEvent* event) override;
    void timerEvent(QTimerEvent* event) override;

private:
    int m_animationDelayTimerID = 0;

    // 屏幕可能先于窗口被平台销毁，用 QPointer 避免悬垂引用
    QPointer<QScreen> m_screen;
    bool m_enableAnimation = false;

    bool m_blurBackground = false;
    qreal m_blurOpacity = 0;
    QPropertyAnimation* m_blurAnimation = nullptr;

    BackgroundData m_background;
    // 直接铺满时共享固定图，其余情况缓存按窗口尺寸缩放的图像。
    QImage m_scaledBackground;
    QSize m_cachedTargetSize;
    // 通用背景淡入：1 为完全显示，0 为不透明黑底
    qreal m_backgroundOpacity = 1.0;
    QVariantAnimation* m_backgroundFadeAnimation = nullptr;

    QTimer* m_delayRaiseTimer = nullptr;
};
}  // namespace ScreenSaver
}  // namespace Kiran
#endif  //KIRAN_SCREENSAVER_SRC_VIEW_WINDOW_H_
