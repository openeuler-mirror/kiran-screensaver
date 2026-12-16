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
#include "dbus-session.h"
#include <QDebug>
#include <QProcess>
#include <QTest>

QProcess* DBusSession::dbusSessionProcess = nullptr;

bool DBusSession::initDBusSession()
{
    if (DBusSession::dbusSessionProcess)
    {
        return true;
    }

    QScopedPointer<DBusSession> process(new DBusSession());
    process->start("/usr/bin/dbus-daemon", QStringList() << "--print-address"
                                                         << "--nofork"
                                                         << "--session",
                   QIODevice::ReadOnly);
    process->waitForStarted();
    if (process->state() != QProcess::Running)
    {
        qCritical() << "Failed to start dbus-daemon" << process->errorString();
        return false;
    }

    // dbus-daemon 会把地址作为一行写到 stdout，waitForReadyRead 一有数据就返回，
    // 10s 只是异常情况下的上界
    const int kAddressTimeoutMs = 10000;
    if (!process->waitForReadyRead(kAddressTimeoutMs))
    {
        qCritical() << "dbus-daemon did not print a session address";
        process->kill();
        process->waitForFinished(1000);
        return false;
    }

    dbusSessionProcess = process.take();
    const QByteArray dbusAddress = dbusSessionProcess->readLine().trimmed();
    if (dbusAddress.isEmpty())
    {
        qCritical() << "dbus-daemon returned an empty session address";
        dbusSessionProcess->kill();
        dbusSessionProcess->waitForFinished(1000);
        delete dbusSessionProcess;
        dbusSessionProcess = nullptr;
        return false;
    }

    qAddPostRoutine(+[]()
                    {
                        if (dbusSessionProcess)
                        {
                            QProcess* processToStop = dbusSessionProcess;
                            dbusSessionProcess = nullptr;
                            processToStop->terminate();
                            if (!processToStop->waitForFinished(1000))
                            {
                                processToStop->kill();
                                processToStop->waitForFinished(1000);
                            }
                            delete processToStop;
                        }
                    });

    qputenv("DBUS_SESSION_BUS_ADDRESS", dbusAddress);
    qputenv("XDG_CURRENT_DESKTOP", "KIRAN");
    return true;
}
