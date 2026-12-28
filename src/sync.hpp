#pragma once
#include <mutex>
#ifndef _WIN32
#include <condition_variable>
#endif

namespace slate {
#ifdef _WIN32
// The C++ library for MinGW builds its locks on semaphores. Those of Windows itself wake
// a thread several times faster.
class Mutex {
    void* state = nullptr; // An SRWLOCK.
    friend class Condition;

  public:
    Mutex() = default;
    Mutex(const Mutex&) = delete;
    Mutex& operator=(const Mutex&) = delete;
    void lock();
    bool try_lock();
    void unlock();
};
class Condition {
    void* state = nullptr; // A CONDITION_VARIABLE.

  public:
    Condition() = default;
    Condition(const Condition&) = delete;
    Condition& operator=(const Condition&) = delete;
    void wait(std::unique_lock<Mutex>&);
    template <class Ready> void wait(std::unique_lock<Mutex>& lock, Ready ready) {
        while (!ready())
            wait(lock);
    }
    void notify_one();
    void notify_all();
};
#else
using Mutex = std::mutex;
using Condition = std::condition_variable;
#endif
} // namespace slate
