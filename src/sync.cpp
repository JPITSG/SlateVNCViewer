#include "sync.hpp"
#ifdef _WIN32
#include <windows.h>

namespace slate {
static_assert(sizeof(SRWLOCK) == sizeof(void*) && sizeof(CONDITION_VARIABLE) == sizeof(void*));
namespace {
// Both start out as zero, like the pointer that holds them.
PSRWLOCK lockOf(void*& state) {
    return reinterpret_cast<PSRWLOCK>(&state);
}
PCONDITION_VARIABLE conditionOf(void*& state) {
    return reinterpret_cast<PCONDITION_VARIABLE>(&state);
}
} // namespace
void Mutex::lock() {
    AcquireSRWLockExclusive(lockOf(state));
}
bool Mutex::try_lock() {
    return TryAcquireSRWLockExclusive(lockOf(state));
}
void Mutex::unlock() {
    ReleaseSRWLockExclusive(lockOf(state));
}
void Condition::wait(std::unique_lock<Mutex>& lock) {
    SleepConditionVariableSRW(conditionOf(state), lockOf(lock.mutex()->state), INFINITE, 0);
}
void Condition::notify_one() {
    WakeConditionVariable(conditionOf(state));
}
void Condition::notify_all() {
    WakeAllConditionVariable(conditionOf(state));
}
} // namespace slate
#endif
