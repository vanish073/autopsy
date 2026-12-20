// The record that travels from the kernel probes to the collector.
//
// Included by both sides: autopsy.bpf.c (C, inside the kernel) and the C++
// collector. Both must agree on every byte, so it uses only fixed-size types
// and spells out its padding.
#ifndef AUTOPSY_EVENTS_H
#define AUTOPSY_EVENTS_H

#ifndef __VMLINUX_H__  // the kernel side already has these types from vmlinux.h
#include <linux/types.h>
#endif

#define AUTOPSY_COMM_LEN 16

enum autopsy_event_type {
	EV_EXEC = 1,  // the target program started; `task` is its main thread
	EV_NEW,       // `task` was created by `other` and is now runnable
	EV_SWITCH,    // `task` left the CPU and `other` got it
	EV_WAKEUP,    // `task` became runnable; see `other` below
	EV_EXIT,      // `task` is finishing; one last EV_SWITCH follows
	EV_REQ_START, // `task` begins to handle request `request_id`
	EV_REQ_END,   // `task` is done with request `request_id`
};

// The kernel's state bit for a thread that will never run again.
#define AUTOPSY_STATE_DEAD 0x80

// Ids here are the kernel's GLOBAL ids, not the ones `ps` shows inside WSL
// (bugs.md, B12).
struct autopsy_task {
	__u32 tid;
	__u32 tgid;  // the process the thread belongs to
	char comm[AUTOPSY_COMM_LEN];
};

struct autopsy_event {
	__u64 time_ns;  // bpf_ktime_get_ns(), the same clock as CLOCK_MONOTONIC
	__u32 type;     // enum autopsy_event_type
	__u32 cpu;

	struct autopsy_task task;
	// EV_SWITCH: the thread that got the CPU.
	// EV_NEW:    the creator.
	// EV_WAKEUP: the thread that was on the CPU where the wakeup was issued.
	//            That is the waker, unless an interrupt did the waking; then
	//            it is only a bystander (bugs.md, B15). tid 0 = CPU was idle,
	//            or the waker is unknown if comm is empty.
	struct autopsy_task other;

	__u32 inner_tid;   // EV_EXEC, EV_NEW: `task`'s id as seen inside WSL
	__u32 prev_state;  // EV_SWITCH: raw kernel state bits of `task`
	// EV_SWITCH: 1 = interrupted while running kernel code. A thread whose turn
	// ends while it runs its own code has 0, so 0 does not mean it volunteered.
	__u8 preempt;
	__u8 runnable;     // EV_SWITCH: 1 = `task` is still on the run queue
	__u8 pad[6];

	union {
		// EV_SWITCH, only when `task` leaves for good: the kernel's own
		// totals for the thread's whole life, the same counters
		// /proc/<tid>/schedstat shows. Autopsy never computes with them.
		// They are there to check it against.
		struct {
			__u64 kernel_on_cpu_ns;
			__u64 kernel_runnable_ns;
			__u64 kernel_turns;
		};
		// EV_REQ_START, EV_REQ_END.
		struct {
			__u64 request_id;
			// Events lost on the whole machine so far. If this differs
			// between start and end, something was lost while the
			// request was running, and its ledger cannot be trusted.
			__u64 lost_so_far;
		};
	};
};

#endif
