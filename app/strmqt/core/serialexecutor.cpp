#include "serialexecutor.h"

#include <pthread.h>

namespace StrmQt {

namespace {
std::mutex g_LiveMutex;
std::condition_variable g_LiveCondition;
int g_Live = 0;
}

struct SerialExecutor::State
{
    std::mutex mutex;
    std::condition_variable wake;
    // Keyed by (due time, id), so tasks due together run in the order given.
    std::map<std::pair<Clock::time_point, TaskId>, Task> tasks;
    TaskId nextId = 1;
    bool shutdown = false;
    std::thread::id threadId;
};

SerialExecutor::SerialExecutor(std::string name)
    : m_State(std::make_shared<State>())
{
    {
        std::lock_guard<std::mutex> lock(g_LiveMutex);
        g_Live++;
    }

    std::shared_ptr<State> state = m_State;
    std::thread thread([state, name]() {
#ifdef __linux__
        pthread_setname_np(pthread_self(), name.substr(0, 15).c_str());
#else
        (void)name;
#endif
        std::unique_lock<std::mutex> lock(state->mutex);
        state->threadId = std::this_thread::get_id();
        while (true) {
            if (state->tasks.empty()) {
                if (state->shutdown) {
                    break;
                }
                state->wake.wait(lock);
                continue;
            }
            auto first = state->tasks.begin();
            Clock::time_point due = first->first.first;
            if (state->shutdown && due > Clock::now()) {
                // Delayed work is dropped at shutdown; what is due now still runs.
                state->tasks.erase(first);
                continue;
            }
            if (due > Clock::now()) {
                state->wake.wait_until(lock, due);
                continue;
            }
            Task task = std::move(first->second);
            state->tasks.erase(first);
            lock.unlock();
            task();
            task = nullptr;
            lock.lock();
        }
        lock.unlock();

        std::lock_guard<std::mutex> live(g_LiveMutex);
        g_Live--;
        g_LiveCondition.notify_all();
    });
    thread.detach();
}

SerialExecutor::~SerialExecutor()
{
    shutdown();
}

bool SerialExecutor::post(Task task)
{
    return schedule(std::chrono::milliseconds(0), std::move(task)) != 0;
}

SerialExecutor::TaskId SerialExecutor::schedule(std::chrono::milliseconds delay, Task task)
{
    std::lock_guard<std::mutex> lock(m_State->mutex);
    if (m_State->shutdown) {
        return 0;
    }
    TaskId id = m_State->nextId++;
    Clock::time_point due = Clock::now() + (delay.count() > 0 ? delay : std::chrono::milliseconds(0));
    m_State->tasks.emplace(std::make_pair(due, id), std::move(task));
    m_State->wake.notify_all();
    return id;
}

void SerialExecutor::cancel(TaskId id)
{
    if (id == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_State->mutex);
    for (auto it = m_State->tasks.begin(); it != m_State->tasks.end(); ++it) {
        if (it->first.second == id) {
            m_State->tasks.erase(it);
            return;
        }
    }
}

void SerialExecutor::shutdown()
{
    std::lock_guard<std::mutex> lock(m_State->mutex);
    m_State->shutdown = true;
    m_State->wake.notify_all();
}

bool SerialExecutor::isShutdown() const
{
    std::lock_guard<std::mutex> lock(m_State->mutex);
    return m_State->shutdown;
}

bool SerialExecutor::onThread() const
{
    std::lock_guard<std::mutex> lock(m_State->mutex);
    return std::this_thread::get_id() == m_State->threadId;
}

void SerialExecutor::runDetached(std::string name, Task task)
{
    SerialExecutor worker(std::move(name));
    worker.post(std::move(task));
    // The thread runs what is queued, then exits by itself.
}

bool SerialExecutor::waitForAll(std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(g_LiveMutex);
    return g_LiveCondition.wait_for(lock, timeout, []() { return g_Live == 0; });
}

}
