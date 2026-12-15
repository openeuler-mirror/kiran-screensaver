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

#include "background-types.h"

#include <QTest>
#include <QVariant>

using namespace Kiran::ScreenSaver;

namespace
{
// 测试用任意值：不代表 Prefs 默认半径或真实屏幕尺寸
const quint64 kRequestId = 12;
const ScreenToken kScreenTokenValue = 34;
const QSize kExpectedPixelSize(900, 600);
const int kTaskRadius = 20;
}  // namespace

class TestBackgroundTypes : public QObject
{
    Q_OBJECT
private slots:
    void testBackgroundTaskIdentity();
    void testFailedResultHasNoImage();
    void testErrorWithImageIsNotSuccess();
};

void TestBackgroundTypes::testBackgroundTaskIdentity()
{
    BackgroundTaskId id;
    id.requestId = kRequestId;
    id.screenToken = kScreenTokenValue;

    BlurTaskSpec spec;
    spec.id = id;
    spec.expectedPixelSize = kExpectedPixelSize;
    spec.radius = kTaskRadius;

    // 模拟工作线程完成后的结果，标识仅做值拷贝
    BlurResult result;
    result.id = spec.id;
    result.image = QImage(spec.expectedPixelSize, QImage::Format_ARGB32_Premultiplied);
    result.image.fill(Qt::black);

    // 逐字段校验 requestId、screenToken 保持
    QCOMPARE(result.id.requestId, kRequestId);
    QCOMPARE(result.id.screenToken, kScreenTokenValue);
    QVERIFY(result.success());

    // 值类型必须可经 QVariant 往返，供跨线程信号使用
    const QVariant stored = QVariant::fromValue(result);
    const BlurResult restored = stored.value<BlurResult>();
    QCOMPARE(restored.id.requestId, kRequestId);
    QCOMPARE(restored.id.screenToken, kScreenTokenValue);
    QVERIFY(!restored.image.isNull());
    QCOMPARE(restored.image.size(), result.image.size());

    // 默认标识是无效值 0，半径 0 表示调用方尚未赋值
    const BackgroundTaskId emptyId;
    QCOMPARE(emptyId.requestId, quint64(0));
    QCOMPARE(emptyId.screenToken, ScreenToken(0));
    QCOMPARE(BlurTaskSpec().radius, 0);
    QCOMPARE(BlurTaskSpec().downsampleFactor, 1);
    QVERIFY(!BackgroundData().fillWindow);
}

void TestBackgroundTypes::testFailedResultHasNoImage()
{
    BlurResult failed;
    failed.id.requestId = 1;
    failed.error = QStringLiteral("blur failed");

    // 失败结果不得携带图像
    QVERIFY(!failed.success());
    QVERIFY(failed.image.isNull());

    // 图像与错误同时为空同样不算成功
    const BlurResult empty;
    QVERIFY(!empty.success());

    BlurResult succeeded;
    succeeded.image = QImage(64, 48, QImage::Format_ARGB32_Premultiplied);
    succeeded.image.fill(Qt::black);
    QVERIFY(succeeded.success());
    QVERIFY(succeeded.error.isEmpty());
}

void TestBackgroundTypes::testErrorWithImageIsNotSuccess()
{
    BlurResult failed;
    failed.image = QImage(kExpectedPixelSize, QImage::Format_ARGB32_Premultiplied);
    failed.image.fill(Qt::black);
    failed.error = QStringLiteral("blur failed");

    // 携带错误时必须视为失败，即使图像非空
    QVERIFY(!failed.image.isNull());
    QVERIFY(!failed.error.isEmpty());
    QVERIFY(!failed.success());
}

QTEST_MAIN(TestBackgroundTypes)

#include "test-background-types.moc"
