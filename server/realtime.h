#ifndef REALTIME_H
#define REALTIME_H

/* Give the calling thread real-time priority prio on that CPU, which it
 * then runs on only. Not with a single CPU, or where it can't have that one
 * (a cpuset, or taskset), where a SCHED_FIFO thread would starve everything
 * else on it; nor without CAP_SYS_NICE. Then it says so and carries on
 * without. */
void thread_init_realtime(const char *name, int prio, int cpu);

#endif
