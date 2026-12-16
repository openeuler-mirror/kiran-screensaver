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

#include "prefs.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGSettings>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTest>
#include <QVariant>
#include <cstdio>

using namespace Kiran::ScreenSaver;

namespace
{
// 与 Prefs 中的定义保持一致（默认 35，合法范围 1–100）；Schema/INI 亦同。
const int kExpectedDefaultRadius = 35;
const int kExpectedMinRadius = 1;
const int kExpectedMaxRadius = 100;
const int kExpectedDefaultDownsample = 4;
const int kExpectedMinDownsample = 1;
const int kExpectedMaxDownsample = 8;

// 子进程场景：每个场景独立进程，避免 Prefs 单例、GLib schema 缓存与 memory backend 跨用例污染
const char kScenarioEnv[] = "PREFS_TEST_SCENARIO";
const char kSchemaNewEnv[] = "PREFS_TEST_SCHEMA_NEW";
const char kSchemaOldEnv[] = "PREFS_TEST_SCHEMA_OLD";
const char kSchemaIniEnv[] = "PREFS_TEST_SCHEMA_INI";

int g_failures = 0;

void childCheck(bool ok, const char* expression, int line)
{
    if (!ok)
    {
        std::fprintf(stderr, "CHILD-CHECK-FAILED line=%d: %s\n", line, expression);
        ++g_failures;
    }
}

#define CHILD_CHECK(condition) childCheck((condition), #condition, __LINE__)

// 屏蔽系统 schema，仅暴露指定目录：GLib 要求 XDG_DATA_DIRS 指向真实存在的目录，
// 且至少存在一个 schema，否则 g_settings_schema_source_get_default() 会直接中止进程。
void applySchemaIsolation(const QString& schemaDir, const QString& existingEmptyDataDir)
{
    qputenv("GSETTINGS_BACKEND", "memory");
    qputenv("XDG_DATA_DIRS", existingEmptyDataDir.toLocal8Bit());
    // 同时隔离用户级数据目录，避免 ~/.local/share/glib-2.0/schemas 中的同名 schema 泄漏
    qputenv("XDG_DATA_HOME", existingEmptyDataDir.toLocal8Bit());
    if (schemaDir.isEmpty())
        qunsetenv("GSETTINGS_SCHEMA_DIR");
    else
        qputenv("GSETTINGS_SCHEMA_DIR", schemaDir.toLocal8Bit());
}

// 默认使用构建目录下的 fixtures，便于不经 CTest 直接运行；CTest 环境变量可覆盖。
QString schemaDir(const char* envName, const QString& defaultSubdir)
{
    const QString fromEnv = QString::fromLocal8Bit(qgetenv(envName));
    if (!fromEnv.isEmpty())
        return fromEnv;
    return QCoreApplication::applicationDirPath() + QLatin1Char('/') + defaultSubdir;
}

QByteArray iniText(const QString& enabledValue, const QString& radiusValue,
                   const QString& downsampleValue = QString())
{
    QByteArray content("[General]\n");
    if (!enabledValue.isNull())
        content += "dynamicBackgroundEnabled=" + enabledValue.toUtf8() + "\n";
    if (!radiusValue.isNull())
        content += "dynamicBackgroundBlurRadius=" + radiusValue.toUtf8() + "\n";
    if (!downsampleValue.isNull())
        content += "dynamicBackgroundDownsampleFactor=" + downsampleValue.toUtf8() + "\n";
    return content;
}

bool writeIni(const QString& path, const QByteArray& content)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        std::fprintf(stderr, "cannot open %s for write: %s\n", path.toUtf8().constData(), qPrintable(file.errorString()));
        return false;
    }
    const bool ok = file.write(content) == content.size();
    file.close();
    return ok;
}

// 仅测试目标定义 KIRAN_TEST_SCREENSAVER_CONFIG_FILE，Prefs 以该路径读写 INI。
QString testConfigFilePath()
{
    return QString::fromUtf8(KIRAN_TEST_SCREENSAVER_CONFIG_FILE);
}

bool waitForPrefs(Prefs* prefs, bool enabled, int radius, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs)
    {
        if (prefs->getDynamicBackgroundEnabled() == enabled && prefs->getDynamicBackgroundBlurRadius() == radius)
            return true;
        QTest::qWait(50);
    }
    return prefs->getDynamicBackgroundEnabled() == enabled && prefs->getDynamicBackgroundBlurRadius() == radius;
}

int runDefaultStaticMode()
{
    QTemporaryDir emptyDataDir;
    applySchemaIsolation(schemaDir(kSchemaNewEnv, QStringLiteral("prefs-schemas-new")), emptyDataDir.path());

    Prefs* prefs = Prefs::getInstance();
    CHILD_CHECK(prefs->init());
    // 新 Schema 默认应保持静态：enabled=false、半径=35
    CHILD_CHECK(!prefs->getDynamicBackgroundEnabled());
    CHILD_CHECK(prefs->getDynamicBackgroundBlurRadius() == kExpectedDefaultRadius);
    CHILD_CHECK(prefs->getDynamicBackgroundDownsampleFactor() == kExpectedDefaultDownsample);
    // 确认新 Schema 确实被加载（其他既有键可读）
    CHILD_CHECK(prefs->getScreensaverTheme() == QStringLiteral("classical"));
    return g_failures == 0 ? 0 : 1;
}

int runOldSchemaMissingKeys()
{
    QTemporaryDir emptyDataDir;
    applySchemaIsolation(schemaDir(kSchemaOldEnv, QStringLiteral("prefs-schemas-old")), emptyDataDir.path());

    // 先确认夹具确实是缺新键的旧 schema，避免测试因加载了错误 schema 而“假通过”
    {
        QGSettings oldSettings(QByteArrayLiteral("com.kylinsec.kiran.screensaver"), QByteArray());
        const QStringList oldKeys = oldSettings.keys();
        CHILD_CHECK(!oldKeys.contains(QStringLiteral("dynamicBackgroundEnabled")));
        CHILD_CHECK(!oldKeys.contains(QStringLiteral("dynamicBackgroundBlurRadius")));
    }

    Prefs* prefs = Prefs::getInstance();
    CHILD_CHECK(prefs->init());
    // 旧 Schema 缺少新键：默认静态、默认半径，且不崩溃
    CHILD_CHECK(!prefs->getDynamicBackgroundEnabled());
    CHILD_CHECK(prefs->getDynamicBackgroundBlurRadius() == kExpectedDefaultRadius);
    CHILD_CHECK(prefs->getDynamicBackgroundDownsampleFactor() == kExpectedDefaultDownsample);
    // 证明加载的是旧 Schema 而非回退 INI：旧 Schema 的既有值生效
    CHILD_CHECK(prefs->getScreensaverTheme() == QStringLiteral("classical"));
    CHILD_CHECK(prefs->getIdleActivationLock());
    return g_failures == 0 ? 0 : 1;
}

int runNewSchemaReadAndChange()
{
    QTemporaryDir emptyDataDir;
    applySchemaIsolation(schemaDir(kSchemaNewEnv, QStringLiteral("prefs-schemas-new")), emptyDataDir.path());

    // 初始化前写入非默认值，验证 init() 确实从 GSettings 读取，而非仅命中构造函数默认值
    QGSettings settings(QByteArrayLiteral("com.kylinsec.kiran.screensaver"), QByteArray());
    settings.set(QStringLiteral("dynamicBackgroundEnabled"), QVariant(true));
    settings.set(QStringLiteral("dynamicBackgroundBlurRadius"), QVariant(42));
    settings.set(QStringLiteral("dynamicBackgroundDownsampleFactor"), QVariant(2));

    Prefs* prefs = Prefs::getInstance();
    CHILD_CHECK(prefs->init());
    CHILD_CHECK(prefs->getDynamicBackgroundEnabled());
    CHILD_CHECK(prefs->getDynamicBackgroundBlurRadius() == 42);
    CHILD_CHECK(prefs->getDynamicBackgroundDownsampleFactor() == 2);

    // 通过真实 GSettings 修改，验证 getter 走 handleGSettingsChanged 更新
    settings.set(QStringLiteral("dynamicBackgroundBlurRadius"), QVariant(50));
    CHILD_CHECK(waitForPrefs(prefs, true, 50, 2000));

    settings.set(QStringLiteral("dynamicBackgroundDownsampleFactor"), QVariant(6));
    QElapsedTimer factorTimer;
    factorTimer.start();
    while (prefs->getDynamicBackgroundDownsampleFactor() != 6 && factorTimer.elapsed() < 2000)
        QTest::qWait(50);
    CHILD_CHECK(prefs->getDynamicBackgroundDownsampleFactor() == 6);

    // 边界值 max 也应生效
    settings.set(QStringLiteral("dynamicBackgroundBlurRadius"), QVariant(kExpectedMaxRadius));
    CHILD_CHECK(waitForPrefs(prefs, true, kExpectedMaxRadius, 2000));

    // 关闭开关，半径保持
    settings.set(QStringLiteral("dynamicBackgroundEnabled"), QVariant(false));
    CHILD_CHECK(waitForPrefs(prefs, false, kExpectedMaxRadius, 2000));

    settings.set(QStringLiteral("dynamicBackgroundBlurRadius"), QVariant(60));
    CHILD_CHECK(waitForPrefs(prefs, false, 60, 2000));

    return g_failures == 0 ? 0 : 1;
}

int runIniMissingInvalidReload()
{
    QTemporaryDir emptyDataDir;
    const QString iniPath = testConfigFilePath();
    CHILD_CHECK(QDir().mkpath(QFileInfo(iniPath).absolutePath()));

    // 仅暴露 power/appearance Schema，screensaver Schema 不可用，强制走 INI
    applySchemaIsolation(schemaDir(kSchemaIniEnv, QStringLiteral("prefs-schemas-ini")), emptyDataDir.path());
    if (QGSettings::isSchemaInstalled(QByteArrayLiteral("com.kylinsec.kiran.screensaver")))
    {
        std::fprintf(stderr, "screensaver schema unexpectedly visible, INI isolation failed\n");
        ++g_failures;
    }

    // 缺少新键 → 默认静态/35
    CHILD_CHECK(writeIni(iniPath, iniText(QString(), QString())));
    Prefs* prefs = Prefs::getInstance();
    CHILD_CHECK(prefs->init());
    CHILD_CHECK(!prefs->getDynamicBackgroundEnabled());
    CHILD_CHECK(prefs->getDynamicBackgroundBlurRadius() == kExpectedDefaultRadius);

    // 合法非默认值 → true/60，验证 watcher 重载
    CHILD_CHECK(writeIni(iniPath, iniText(QStringLiteral("true"), QStringLiteral("60"))));
    CHILD_CHECK(waitForPrefs(prefs, true, 60, 3000));

    // 非法布尔（Qt 对任意非空字符串 toBool() 为 true，必须严格解析为 false）与越界半径 0，
    // 由前一状态 true/60 回落到静态/35，证明这是真实重载而非空转
    // 旧版 QSettings 可能复用大小与秒级修改时间均相同的文件缓存。
    const QByteArray invalid = iniText(QStringLiteral("maybe"), QStringLiteral("0")) +
                               QByteArrayLiteral("\n; invalid values\n");
    CHILD_CHECK(writeIni(iniPath, invalid));
    CHILD_CHECK(waitForPrefs(prefs, false, kExpectedDefaultRadius, 3000));

    // 合法布尔 TRUE（大小写不敏感）与越界半径 101 → enabled=true，半径回退 35
    CHILD_CHECK(writeIni(iniPath, iniText(QStringLiteral("TRUE"), QStringLiteral("101"))));
    CHILD_CHECK(waitForPrefs(prefs, true, kExpectedDefaultRadius, 3000));

    // 数字字符串半径与非法布尔 → false/80
    CHILD_CHECK(writeIni(iniPath, iniText(QStringLiteral("garbage"), QStringLiteral("80"))));
    CHILD_CHECK(waitForPrefs(prefs, false, 80, 3000));

    // 合法 false 且缺省半径 → 静态/35
    CHILD_CHECK(writeIni(iniPath, iniText(QStringLiteral("false"), QString())));
    CHILD_CHECK(waitForPrefs(prefs, false, kExpectedDefaultRadius, 3000));
    return g_failures == 0 ? 0 : 1;
}

int runIniReadOnInit()
{
    QTemporaryDir emptyDataDir;
    const QString iniPath = testConfigFilePath();
    CHILD_CHECK(QDir().mkpath(QFileInfo(iniPath).absolutePath()));

    applySchemaIsolation(schemaDir(kSchemaIniEnv, QStringLiteral("prefs-schemas-ini")), emptyDataDir.path());
    if (QGSettings::isSchemaInstalled(QByteArrayLiteral("com.kylinsec.kiran.screensaver")))
    {
        std::fprintf(stderr, "screensaver schema unexpectedly visible, INI isolation failed\n");
        ++g_failures;
    }

    // 初始化前写入合法非默认值，验证 fillMissingFromIni 确实读取 INI
    CHILD_CHECK(writeIni(iniPath, iniText(QStringLiteral("true"), QStringLiteral("70"),
                                          QStringLiteral("2"))));
    Prefs* prefs = Prefs::getInstance();
    CHILD_CHECK(prefs->init());
    CHILD_CHECK(prefs->getDynamicBackgroundEnabled());
    CHILD_CHECK(prefs->getDynamicBackgroundBlurRadius() == 70);
    CHILD_CHECK(prefs->getDynamicBackgroundDownsampleFactor() == 2);

    // QSettings 会复用同大小、同时间戳的 INI 缓存，追加注释确保立即写入也能被识别。
    const QByteArray updated = iniText(QStringLiteral("true"), QStringLiteral("75"),
                                    QStringLiteral("2")) + QByteArrayLiteral("\n; reload fixture\n");
    CHILD_CHECK(writeIni(iniPath, updated));
    CHILD_CHECK(waitForPrefs(prefs, true, 75, 3000));
    return g_failures == 0 ? 0 : 1;
}

int runChildScenario(const QByteArray& scenario)
{
    if (scenario == "default-static-mode")
        return runDefaultStaticMode();
    if (scenario == "old-schema-missing-keys")
        return runOldSchemaMissingKeys();
    if (scenario == "new-schema-read-and-change")
        return runNewSchemaReadAndChange();
    if (scenario == "ini-missing-invalid-reload")
        return runIniMissingInvalidReload();
    if (scenario == "ini-read-on-init")
        return runIniReadOnInit();

    std::fprintf(stderr, "unknown scenario: %s\n", scenario.constData());
    return 2;
}
}  // namespace

class TestPrefsBackground : public QObject
{
    Q_OBJECT
private slots:
    void testBlurRadiusRange_data();
    void testBlurRadiusRange();
    void testDownsampleFactorRange_data();
    void testDownsampleFactorRange();
    void testDefaultConfigPath();
    void testDefaultStaticMode();
    void testOldSchemaMissingKeys();
    void testNewSchemaReadAndChange();
    void testIniMissingInvalidReload();
    void testIniReadOnInit();

private:
    bool runScenario(const QString& scenario, QString* error);
};

bool TestPrefsBackground::runScenario(const QString& scenario, QString* error)
{
    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QString::fromLatin1(kScenarioEnv), scenario);
    process.setProcessEnvironment(environment);

    process.start(QCoreApplication::applicationFilePath(), QStringList());
    if (!process.waitForStarted(5000))
    {
        *error = QStringLiteral("failed to start child process: ") + process.errorString();
        return false;
    }
    if (!process.waitForFinished(30000))
    {
        process.kill();
        process.waitForFinished(2000);
        *error = QStringLiteral("child process timed out for scenario ") + scenario;
        return false;
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
    {
        *error = QStringLiteral("child scenario %1 failed: %2")
                     .arg(scenario, QString::fromLocal8Bit(process.readAllStandardError()));
        return false;
    }
    return true;
}

void TestPrefsBackground::testBlurRadiusRange_data()
{
    QTest::addColumn<QVariant>("input");
    QTest::addColumn<int>("expected");

    QTest::newRow("default-35") << QVariant(kExpectedDefaultRadius) << kExpectedDefaultRadius;
    QTest::newRow("min") << QVariant(kExpectedMinRadius) << kExpectedMinRadius;
    QTest::newRow("max") << QVariant(kExpectedMaxRadius) << kExpectedMaxRadius;
    QTest::newRow("zero") << QVariant(0) << kExpectedDefaultRadius;
    QTest::newRow("negative") << QVariant(-7) << kExpectedDefaultRadius;
    QTest::newRow("max+1") << QVariant(kExpectedMaxRadius + 1) << kExpectedDefaultRadius;
    QTest::newRow("numeric-string") << QVariant(QStringLiteral("60")) << 60;
    QTest::newRow("invalid-string") << QVariant(QStringLiteral("abc")) << kExpectedDefaultRadius;
    QTest::newRow("empty-string") << QVariant(QString()) << kExpectedDefaultRadius;
    QTest::newRow("null-variant") << QVariant() << kExpectedDefaultRadius;
}

void TestPrefsBackground::testBlurRadiusRange()
{
    QFETCH(QVariant, input);
    QFETCH(int, expected);

    QCOMPARE(Prefs::normalizeBlurRadius(input), expected);
}

void TestPrefsBackground::testDownsampleFactorRange_data()
{
    QTest::addColumn<QVariant>("input");
    QTest::addColumn<int>("expected");

    QTest::newRow("default-4") << QVariant(kExpectedDefaultDownsample) << kExpectedDefaultDownsample;
    QTest::newRow("min") << QVariant(kExpectedMinDownsample) << kExpectedMinDownsample;
    QTest::newRow("max") << QVariant(kExpectedMaxDownsample) << kExpectedMaxDownsample;
    QTest::newRow("zero") << QVariant(0) << kExpectedDefaultDownsample;
    QTest::newRow("negative") << QVariant(-2) << kExpectedDefaultDownsample;
    QTest::newRow("max+1") << QVariant(kExpectedMaxDownsample + 1) << kExpectedDefaultDownsample;
    QTest::newRow("numeric-string") << QVariant(QStringLiteral("3")) << 3;
    QTest::newRow("invalid-string") << QVariant(QStringLiteral("abc")) << kExpectedDefaultDownsample;
}

void TestPrefsBackground::testDownsampleFactorRange()
{
    QFETCH(QVariant, input);
    QFETCH(int, expected);

    QCOMPARE(Prefs::normalizeDownsampleFactor(input), expected);
}

void TestPrefsBackground::testDefaultConfigPath()
{
#ifdef KIRAN_EXPECTED_CONFIG_FILE
    // 生产构建未定义 KIRAN_TEST_SCREENSAVER_CONFIG_FILE，使用的是 config.h 生成的绝对安装路径
    const QString actual = QString::fromUtf8(SCREENSAVER_CONFIG_FILE);
    const QString expected = QString::fromUtf8(KIRAN_EXPECTED_CONFIG_FILE);
    QVERIFY2(actual.startsWith(QLatin1Char('/')), qPrintable(actual));
    QCOMPARE(actual, expected);

    // 测试专用路径必须不同于生产默认路径，且位于构建目录内，避免误写 /etc
    const QString testPath = QString::fromUtf8(KIRAN_TEST_SCREENSAVER_CONFIG_FILE);
    QVERIFY2(testPath != actual, qPrintable(testPath));
    QVERIFY2(testPath.startsWith(QCoreApplication::applicationDirPath() + QLatin1Char('/')), qPrintable(testPath));
#else
    QFAIL("KIRAN_EXPECTED_CONFIG_FILE is not defined for test-prefs-background");
#endif
}

void TestPrefsBackground::testDefaultStaticMode()
{
    QString error;
    QVERIFY2(runScenario(QStringLiteral("default-static-mode"), &error), qPrintable(error));
}

void TestPrefsBackground::testOldSchemaMissingKeys()
{
    QString error;
    QVERIFY2(runScenario(QStringLiteral("old-schema-missing-keys"), &error), qPrintable(error));
}

void TestPrefsBackground::testNewSchemaReadAndChange()
{
    QString error;
    QVERIFY2(runScenario(QStringLiteral("new-schema-read-and-change"), &error), qPrintable(error));
}

void TestPrefsBackground::testIniMissingInvalidReload()
{
    QString error;
    QVERIFY2(runScenario(QStringLiteral("ini-missing-invalid-reload"), &error), qPrintable(error));
}

void TestPrefsBackground::testIniReadOnInit()
{
    QString error;
    QVERIFY2(runScenario(QStringLiteral("ini-read-on-init"), &error), qPrintable(error));
}

int main(int argc, char** argv)
{
    QCoreApplication application(argc, argv);

    const QByteArray scenario = qgetenv(kScenarioEnv);
    if (!scenario.isEmpty())
        return runChildScenario(scenario);

    TestPrefsBackground testCase;
    return QTest::qExec(&testCase, argc, argv);
}

#include "test-prefs-background.moc"
