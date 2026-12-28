// Platform seam: pin the calling thread to one logical CPU and raise its priority.
// Windows and Linux implementations behind one function; the domain never sees either.
#pragma once

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#endif

namespace qa {

// Returns true when the pin took effect.
inline bool pin_current_thread(int logical_cpu) noexcept {
    if (logical_cpu < 0) return false;
#if defined(_WIN32)
    const DWORD_PTR mask = DWORD_PTR{1} << logical_cpu;
    if (SetThreadAffinityMask(GetCurrentThread(), mask) == 0) return false;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    return true;
#else
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(logical_cpu, &set);
    return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
#endif
}

}  // namespace qa
