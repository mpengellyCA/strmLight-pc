#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace StrmQt {

using Clock = std::chrono::steady_clock;

// One thread that runs tasks in order, now or after a delay, like Java's
// single-thread ScheduledExecutorService the Android fork is written
// around. StrmLight's network work runs on threads like this, never on the
// main thread: while a stream runs, the main thread is in SDL's event loop
// and Qt's events stop.
//
// The thread is detached; shutdown() lets it finish what is queued now
// (delayed tasks are dropped) and exit. waitForAll() lets main() wait for
// every executor's thread before the process tears down.
class SerialExecutor
{
public:
    using Task = std::function<void()>;
    using TaskId = std::uint64_t;

    explicit SerialExecutor(std::string name);
    ~SerialExecutor(); // shuts down; does not wait

    SerialExecutor(const SerialExecutor&) = delete;
    SerialExecutor& operator=(const SerialExecutor&) = delete;

    // False once shut down.
    bool post(Task task);

    // 0 once shut down.
    TaskId schedule(std::chrono::milliseconds delay, Task task);

    // A task that has not started yet will not run.
    void cancel(TaskId id);

    // Runs what is queued now, drops what is delayed, then the thread exits.
    void shutdown();

    bool isShutdown() const;

    bool onThread() const;

    // Runs one task on a thread of its own, which then exits (counted by
    // waitForAll like any executor's).
    static void runDetached(std::string name, Task task);

    // Waits until every executor's thread has exited, or the timeout passes.
    static bool waitForAll(std::chrono::milliseconds timeout);

private:
    struct State;
    std::shared_ptr<State> m_State;
};

}
