#pragma once

#include <QElapsedTimer>
#include <QTest>
#include <QThread>

#include <functional>

// Waits for `condition`, polling every 10 ms, up to `timeoutMs`.
inline bool waitFor(const std::function<bool()>& condition, int timeoutMs = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > timeoutMs) {
            return false;
        }
        QThread::msleep(10);
    }
    return true;
}

#define WAIT_FOR(condition, timeoutMs) QVERIFY2(waitFor([&]() { return bool(condition); }, timeoutMs), #condition)
