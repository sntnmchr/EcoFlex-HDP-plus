// Hold mode of the three task programs, for reading the power of the board.
// With HDC_HOLD=<seconds> in the environment, a task program reads its first data file
// once and then repeats the execution phase for that file (item memory, control signals
// or sequencer program, transfers, result) until the time is over or SIGTERM arrives.
// The data file is not read again, so the board stays in the state of the execution phase.
// Without HDC_HOLD the programs run as before.
#ifndef HDC_HOLD_H
#define HDC_HOLD_H
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static volatile sig_atomic_t hold_stop;
static double hold_secs = -1.0, hold_t0, hold_t1;
static unsigned long hold_reps;

static void hold_signal(int s)
{
	(void)s;
	hold_stop = 1;
}

static double hold_now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

// 1 in hold mode
static int hold_on(void)
{
	if (hold_secs < 0.0)
	{
		const char *e = getenv("HDC_HOLD");
		hold_secs = e ? atof(e) : 0.0;
		if (hold_secs > 0.0)
		{
			signal(SIGTERM, hold_signal);
			signal(SIGINT, hold_signal);
			hold_t0 = hold_now();
		}
		else
		{
			hold_secs = 0.0;
		}
	}
	return hold_secs > 0.0;
}

// at the end of one execution phase: 1 = run it again
static int hold_again(void)
{
	const double t = hold_now();
	if (hold_reps++ == 0)
	{
		hold_t1 = t; // the first repetition holds the file read
	}
	if (!hold_stop && t - hold_t0 < hold_secs)
	{
		return 1;
	}
	printf("HOLD repetitions=%lu seconds=%.1f s_per_repetition=%.5f\n", hold_reps, t - hold_t0, hold_reps > 1 ? (t - hold_t1) / (double)(hold_reps - 1) : 0.0);
	return 0;
}
#endif
