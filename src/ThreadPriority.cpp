#include "ThreadPriority.hpp"

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <pthread/qos.h>

#include <atomic>
#include <iostream>
#else
#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <cstring>
#include <iostream>
#endif

void raiseThreadPriority(int offset, std::uint32_t periodNs) {
#if defined(__APPLE__)
    (void)offset;
    // Kept as a fallback in case the real-time policy below is refused.
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);

    mach_timebase_info_data_t timebase{};
    mach_timebase_info(&timebase);
    const auto toMachTime = [&](std::uint32_t ns) {
        return static_cast<std::uint32_t>(std::uint64_t{ns} * timebase.denom / timebase.numer);
    };
    thread_time_constraint_policy_data_t policy{};
    policy.period = toMachTime(periodNs);
    policy.computation = toMachTime(periodNs / 4);
    policy.constraint = toMachTime(periodNs);
    policy.preemptible = true;
    const kern_return_t result =
        thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                          reinterpret_cast<thread_policy_t>(&policy), THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    if (result != KERN_SUCCESS) {
        static std::atomic_bool warned{false};
        if (!warned.exchange(true)) {
            std::cerr << "\033[33mwarning: real-time thread policy refused (kr " << result
                      << "); audio threads run at normal priority.\033[0m\n";
        }
    }
#else
    (void)periodNs;
    sched_param param{};
    param.sched_priority = sched_get_priority_min(SCHED_FIFO) + offset;
    if (const int error = pthread_setschedparam(pthread_self(), SCHED_FIFO, &param); error != 0) {
        static std::atomic_bool warned{false};
        if (!warned.exchange(true)) {
            std::cerr << "\033[33mwarning: SCHED_FIFO refused (" << std::strerror(error)
                      << "); audio threads run at normal priority. Allow real-time priority: "
                         "echo \"$USER - rtprio 95\" | sudo tee "
                         "/etc/security/limits.d/99-interkom.conf, then log in again "
                         "(README, Real-time priority).\033[0m\n";
        }
    }
#endif
}
