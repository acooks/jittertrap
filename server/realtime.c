#include <pthread.h>
#include <sched.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include "realtime.h"

void thread_init_realtime(const char *name, int prio, int cpu)
{
	struct sched_param param = { .sched_priority = prio };
	cpu_set_t all, set;
	int err;

	/* The process's CPUs (the main thread's), not this thread's, which
	 * another thread's pinning may have narrowed */
	if (sched_getaffinity(getpid(), sizeof(all), &all) ||
	    CPU_COUNT(&all) < 2 || !CPU_ISSET(cpu, &all)) {
		syslog(LOG_INFO, "[%s] no CPU %d of its own: running without "
		       "real-time scheduling", name, cpu);
		return;
	}
	CPU_ZERO(&set);
	CPU_SET(cpu, &set);
	err = pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
	if (err) {
		syslog(LOG_WARNING, "[%s] can't run on CPU %d only (%s); "
		       "running without real-time scheduling", name, cpu,
		       strerror(err));
		return;
	}
	/* Not sched_setscheduler, which musl doesn't implement */
	err = pthread_setschedparam(pthread_self(), SCHED_FIFO, &param);
	if (err) {
		/* Then not tied to that CPU either */
		pthread_setaffinity_np(pthread_self(), sizeof(all), &all);
		syslog(LOG_WARNING, "[%s] Failed to set SCHED_FIFO priority %d: "
		       "%s. Running without real-time scheduling. Grant "
		       "CAP_SYS_NICE for RT priority.", name, prio,
		       strerror(err));
	} else
		syslog(LOG_DEBUG, "[%s] SCHED_FIFO %d on CPU%d", name, prio,
		       cpu);
}
