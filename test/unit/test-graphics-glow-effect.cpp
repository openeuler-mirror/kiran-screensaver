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

#include "graphics-glow-effect.h"

#include <QApplication>
#include <QImage>
#include <QLabel>
#include <QPainter>
#include <QTest>

using namespace Kiran::ScreenSaver;

namespace
{
// 与 ScreensaverBase 父 Effect 相同的透明动画配置：distance/blur 为 0 时走提前返回分支
const QColor kBackdrop(150, 150, 150);
const int kBackdropGray = 150;
// 父 Effect 以 0.4 透明度绘制时，白色文字压在背景上的理论灰度
const int kDimmedTextGray = 190;

class GrabHost : public QWidget
{
public:
    explicit GrabHost(QWidget *parent = nullptr) : QWidget(parent)
    {
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        Q_UNUSED(event)
        QPainter painter(this);
        painter.fillRect(rect(), kBackdrop);
    }
};

int maxGrayIn(const QImage &image, const QRect &area)
{
    int maxGray = -1;
    for (int y = area.top(); y <= area.bottom(); ++y)
    {
        for (int x = area.left(); x <= area.right(); ++x)
        {
            maxGray = qMax(maxGray, qGray(image.pixel(x, y)));
        }
    }
    return maxGray;
}

// Effect 首帧可能尚未写入控件缓存，抓图两次以取得稳定像素
QImage grabSettled(QWidget *widget)
{
    widget->grab();
    QCoreApplication::processEvents();
    return widget->grab().toImage();
}

QLabel *makeTextLabel(QWidget *parent, const QString &text, const QPoint &position)
{
    auto *label = new QLabel(text, parent);
    label->setStyleSheet("QLabel{font-family:\"Noto Sans CJK SC Light\";font-size:40px;color:#fefefe;}");
    label->adjustSize();
    label->move(position);
    return label;
}
}  // namespace

class TestGraphicsGlowEffect : public QObject
{
    Q_OBJECT

private slots:
    void testEarlyReturnAppliesOwnOpacityWithoutDimmingSibling();
};

// 防御性行为契约，不是 RED 用例（旧实现下同样通过）：
// distance/blur 为 0 的分支会先设置 painter opacity 再绘制源图。
// 用例校验自身透明度仍然生效（不能通过删除 setOpacity 规避状态泄漏），
// 以及同一父控件内其他文字不会被该透明度影响。
void TestGraphicsGlowEffect::testEarlyReturnAppliesOwnOpacityWithoutDimmingSibling()
{
    GrabHost host;
    host.resize(320, 120);

    QLabel *dimmed = makeTextLabel(&host, "SO", QPoint(20, 30));
    QLabel *plain = makeTextLabel(&host, "OK", QPoint(180, 30));

    auto *effect = new GraphicsGlowEffect(dimmed);
    effect->setXOffset(2);
    effect->setYOffset(2);
    effect->setDistance(0);
    effect->setBlurRadius(0);
    effect->setOpacity(0.4);
    dimmed->setGraphicsEffect(effect);

    host.show();
    const QImage image = grabSettled(&host);
    QCOMPARE(image.devicePixelRatio(), 1.0);

    const int dimmedMax = maxGrayIn(image, dimmed->geometry());
    const int plainMax = maxGrayIn(image, plain->geometry());

    // 自身文字被 0.4 透明度压暗（约 0.4*254+0.6*150），但仍在背景之上
    QVERIFY2(qAbs(dimmedMax - kDimmedTextGray) <= 20,
             qPrintable(QString("dimmed text gray=%1, expected near %2")
                            .arg(dimmedMax)
                            .arg(kDimmedTextGray)));
    // 兄弟控件保持原始亮度，提前返回分支不得把 painter opacity 泄漏给后续绘制
    QVERIFY2(plainMax >= 248,
             qPrintable(QString("sibling text gray=%1, expected >= 248").arg(plainMax)));

    // 透明度 0 时自身完全不可见，兄弟控件依旧不受影响
    effect->setOpacity(0.0);
    const QImage transparentImage = grabSettled(&host);
    QVERIFY2(qAbs(maxGrayIn(transparentImage, dimmed->geometry()) - kBackdropGray) <= 2,
             "zero-opacity effect must not draw its source");
    QVERIFY(maxGrayIn(transparentImage, plain->geometry()) >= 248);
}

QTEST_MAIN(TestGraphicsGlowEffect)
#include "test-graphics-glow-effect.moc"
