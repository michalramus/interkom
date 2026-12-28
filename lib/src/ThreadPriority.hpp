#pragma once

#include <cstdint>

// Raises the calling thread's scheduling priority, for threads that must run
// on time every chunk (mixer, RTP sender). macOS: real-time time-constraint policy
// with the chunk period; without permission it prints one warning and carries on.
// Linux: SCHED_FIFO at the minimum priority plus offset; without permission it prints one warning and carries on
// at normal priority.
void raiseThreadPriority(int offset, std::uint32_t periodNs);
