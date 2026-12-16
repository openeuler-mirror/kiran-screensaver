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

#include "window.h"
#include "animation-define.h"
#include "static-background.h"

#include <QBoxLayout>
#include <QPainter>
#include <QProcess>
#include <QResizeEvent>
#include <QScreen>
#include <QTimer>
#include <QTimerEvent>
#include <QVariantAnimation>
#include <QWindow>
#include <QtMath>

#include <qt5-log-i.h>
#include <QPropertyAnimation>

using namespace Kiran::ScreenSaver;

namespace
{
// 静态模糊动画终值属于既有视觉设计，集中定义避免多处漂移
const qreal kStaticBlurAnimationEndValue = 0.9;
}  // namespace

Window::Window(bool enableAnimation, QScreen *screen)
    : QWidget(nullptr),
      m_enableAnimation(enableAnimation)

{
    setScreen(screen);
    setWindowFlags(Qt::BypassWindowManagerHint | Qt::FramelessWindowHint |
                   Qt::CustomizeWindowHint | Qt::NoDropShadowWindowHint);
    setAttribute(Qt::WA_AlwaysStackOnTop);

    if (m_enableAnimation)
    {
        m_blurAnimation = new QPropertyAnimation(this);
        m_blurAnimation->setTargetObject(this);
        m_blurAnimation->setPropertyName("blurOpacity");
        m_blurAnimation->setStartValue(0.0);
        // 静态模糊层由外部生成，保留既有 0.9 终值以遮盖边缘透明区
        m_blurAnimation->setEndValue(kStaticBlurAnimationEndValue);

        // 静态/动态有效背景共用的淡入；静态模糊层动画仍由 m_blurAnimation 独立负责
        m_backgroundFadeAnimation = new QVariantAnimation(this);
        m_backgroundFadeAnimation->setDuration(BACKGROUND_FADE_IN_DURATION_MS);
        m_backgroundFadeAnimation->setEasingCurve(QEasingCurve::OutCubic);
        connect(m_backgroundFadeAnimation, &QVariantAnimation::valueChanged, this,
                [this](const QVariant &value)
                {
                    m_backgroundOpacity = value.toReal();
                    update();
                });
        connect(m_backgroundFadeAnimation, &QVariantAnimation::finished, this, [this]()
                {
                    m_backgroundOpacity = 1.0;
                    update();
                });
    }

    m_delayRaiseTimer = new QTimer(this);
    m_delayRaiseTimer->setInterval(100);
    m_delayRaiseTimer->setSingleShot(true);
    connect(m_delayRaiseTimer, &QTimer::timeout, this, [this]()
            {
                raise();
                KLOG_INFO() << objectName() << "delay raised";
            });
}

Window::~Window()
{
}

void Window::setScreen(QScreen *screen)
{
    if (m_screen == screen)
        return;

    if (!m_screen.isNull())
    {
        disconnect(m_screen.data(), &QScreen::geometryChanged,
                   this, &Window::handleScreenGeometryChanged);
    }

    if (screen)
    {
        setObjectName(QString("screen_background_%1").arg(screen->name()));
        connect(screen, &QScreen::geometryChanged,
                this, &Window::handleScreenGeometryChanged);
    }
    else
    {
        setObjectName(QString("screen_background_null"));
    }

    m_screen = screen;
    if (!m_screen.isNull())
        handleScreenGeometryChanged(m_screen->geometry());
}

void Window::adjustBackground(const QSize &targetSize)
{
    const bool fixed = m_background.mode == BackgroundMode::FixedImage;
    if (fixed && m_background.fillWindow)
    {
        m_scaledBackground = m_background.rendered;
        return;
    }

    // 静态路径保持 DPR 1，固定图按当前屏幕 DPR 保留物理像素细节。
    const qreal outputDpr = fixed && m_screen ? m_screen->devicePixelRatio() : 1.0;
    if (!m_scaledBackground.isNull() && m_cachedTargetSize == targetSize &&
        qFuzzyCompare(m_scaledBackground.devicePixelRatio(), outputDpr))
        return;

    m_scaledBackground = coverScale(m_background.baseImage(), targetSize, outputDpr);
    m_cachedTargetSize = targetSize;
}

void Window::handleScreenGeometryChanged(const QRect &geometry)
{
    setGeometry(QRect(geometry.topLeft().x(), geometry.topLeft().y(), geometry.width(), geometry.height()));
}

void Window::applyBackground(const BackgroundData &background)
{
    if (background.mode == BackgroundMode::FixedImage && background.rendered.isNull())
        return;

    const bool modeChanged = m_background.mode != background.mode;
    const bool backgroundChanged = m_background.baseImage().cacheKey() != background.baseImage().cacheKey();
    if (modeChanged || backgroundChanged || background.fillWindow != m_background.fillWindow)
        m_scaledBackground = QImage();

    const bool validNewBackground = !background.baseImage().isNull();
    // 只有要求从黑淡入时才启动动画；粗图替换精图走 Immediate，保留当前不透明度直接替换
    const bool startFade = m_enableAnimation && validNewBackground &&
                           (modeChanged || backgroundChanged) &&
                           background.transition == BackgroundTransition::FadeFromBlack;
    if (startFade)
    {
        stopBackgroundFade();
        m_backgroundOpacity = 0.0;
    }
    else if (!validNewBackground || !m_enableAnimation || modeChanged)
    {
        stopBackgroundFade();
    }

    if (modeChanged)
        stopBlurAnimation();

    m_background = background;

    if (modeChanged)
    {
        if (m_background.mode == BackgroundMode::FixedImage || !m_blurBackground)
            m_blurOpacity = 0;
        else
            m_blurOpacity = m_enableAnimation ? kStaticBlurAnimationEndValue : 1.0;
    }

    adjustBackground(size());

    if (startFade && !m_scaledBackground.isNull())
    {
        m_backgroundFadeAnimation->setStartValue(0.0);
        m_backgroundFadeAnimation->setEndValue(1.0);
        m_backgroundFadeAnimation->start();
    }
    else if (!validNewBackground || startFade)
    {
        stopBackgroundFade();
    }

    update();
}

BackgroundMode Window::backgroundMode() const
{
    return m_background.mode;
}

void Window::stopBlurAnimation()
{
    if (m_animationDelayTimerID != 0)
    {
        killTimer(m_animationDelayTimerID);
        m_animationDelayTimerID = 0;
    }

    if (m_blurAnimation)
        m_blurAnimation->stop();
}

void Window::stopBackgroundFade()
{
    if (m_backgroundFadeAnimation)
        m_backgroundFadeAnimation->stop();

    m_backgroundOpacity = 1.0;
}

void Window::drawBackgroundImage(QPainter &painter) const
{
    if (m_background.mode == BackgroundMode::FixedImage && m_background.fillWindow)
    {
        painter.drawImage(rect(), m_scaledBackground);
        return;
    }

    const qreal dpr = m_scaledBackground.devicePixelRatio();
    const QPointF offset((width() - m_scaledBackground.width() / dpr) / 2.0,
                         (height() - m_scaledBackground.height() / dpr) / 2.0);
    painter.drawImage(offset, m_scaledBackground);
}

void Window::resizeEvent(QResizeEvent *event)
{
    // 由原始图片拉升已获得更好的显示效果
    adjustBackground(event->size());

    QWidget::resizeEvent(event);
}

void Window::paintEvent(QPaintEvent *event)
{
    QPainter painter(this);
    painter.setRenderHints(QPainter::SmoothPixmapTransform | QPainter::Antialiasing);

    // 不透明安全底色：无源图或缩放失败时不显示桌面
    painter.fillRect(rect(), Qt::black);

    // 绘制背景：物理像素尺寸换算为逻辑尺寸后居中 cover
    if (!m_scaledBackground.isNull())
    {
        drawBackgroundImage(painter);

        if (m_background.mode == BackgroundMode::BlurTransition &&
            !m_background.rendered.isNull() &&
            m_background.targetLogicalSize == size() &&
            m_blurOpacity > 0)
        {
            painter.save();
            painter.setOpacity(m_blurOpacity);
            painter.drawImage(rect(), m_background.rendered);
            painter.restore();
        }
    }

    // 通用淡入遮罩：只覆盖背景层，子控件（认证界面）不参与
    if (m_backgroundOpacity < 1.0)
    {
        painter.save();
        painter.setOpacity(1.0 - m_backgroundOpacity);
        painter.fillRect(rect(), Qt::black);
        painter.restore();
    }

    QWidget::paintEvent(event);
}

void Window::enterEvent(QEvent *event)
{
    emit mouseEnter();
    QWidget::enterEvent(event);
}

qreal Window::blurOpacity()
{
    return m_blurOpacity;
}

void Window::setBlurOpacity(qreal blurOpacity)
{
    // 固定图不参与静态过渡，忽略残留动画的写回
    if (m_background.mode == BackgroundMode::FixedImage)
        return;

    m_blurOpacity = blurOpacity;
    update();
}

void Window::setBlurBackground(bool blur)
{
    if (m_blurBackground == blur)
    {
        return;
    }

    m_blurBackground = blur;

    // 固定图只记录请求，不执行静态模糊动画
    if (m_background.mode == BackgroundMode::FixedImage)
        return;

    if (m_enableAnimation)
    {
        if (m_animationDelayTimerID != 0)
        {
            killTimer(m_animationDelayTimerID);
        }
        m_animationDelayTimerID = startTimer(m_blurBackground ? BACKGROUND_BLUR_ANIMATION_DELAY_MS : BACKGROUND_UNBLUR_ANIMATION_DELAY_MS);
    }
    else
    {
        if (m_blurBackground)
        {
            m_blurOpacity = 1;
        }
        else
        {
            m_blurOpacity = 0;
        }
        update();
    }
}

bool Window::getBlurBackground()
{
    return m_blurBackground;
}

void Window::timerEvent(QTimerEvent *event)
{
    if (event->timerId() == m_animationDelayTimerID)
    {
        m_blurAnimation->setDirection(m_blurBackground ? QAbstractAnimation::Forward : QAbstractAnimation::Backward);
        m_blurAnimation->setDuration(m_blurBackground ? BACKGROUND_BLUR_ANIMATION_DURATION_MS : BACKGROUND_UNBLUR_ANIMATION_DURATION_MS);
        m_blurAnimation->start();

        killTimer(m_animationDelayTimerID);
        m_animationDelayTimerID = 0;
    }
    QObject::timerEvent(event);
}

void Window::raiseDelay()
{
    m_delayRaiseTimer->start();
}
