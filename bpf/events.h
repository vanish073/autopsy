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
	EV_SWITCH,    // `task` left the CPU and `other` got it. Also sent when neither
	              // is ours, while one of our threads waits for that CPU and is
	              // not paused there
	EV_WAKEUP,    // `task` became runnable; see `other` below
	EV_EXIT,      // `task` is finishing; one last EV_SWITCH follows
	EV_REQ_START, // `task` begins to handle request `request_id`
	EV_REQ_END,   // `task` is done with request `request_id`
	EV_MOVE,      // `task`, still waiting, was moved to the queue of another CPU
	EV_PAUSE,     // a CPU quota ran out: the kernel pauses `group` on `cpu`
	EV_RESUME,    // ... and lets it run again
	EV_RESEND,    // TCP sent a packet again on one of our connections; see `peer`.
	              // `task` is empty: this happens in a timer, whoever was running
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

// The system call a thread is inside, with the arguments that matter for
// `futex`. Read from the registers the kernel saved when the thread entered.
#define AUTOPSY_NO_CALL (-1)  // not in a system call, or not a user thread
struct autopsy_call {
	__s32 number;
	__u32 arg1;  // futex: the operation
	__u64 arg0;  // futex: the address of the lock
	__u32 arg2;  // futex wait: the expected value; futex wake: how many to wake
	__u32 has_arg3;  // futex wait: 1 = there is a timeout
};

// The network connection a thread waits on.
struct autopsy_peer {
	__u64 socket;   // which one; only good for comparing. 0 = not a socket
	__u32 address;  // the other end, IPv4, as sent on the wire. 0 = none or not IPv4
	__u16 port;     // the other end; 0 = none, for example while waiting for a caller
	__u8 family;    // AF_INET, AF_INET6, AF_UNIX, ...
	__u8 is_tcp;
	__u32 resends;  // TCP: packets sent again so far, the kernel's own count
	__u32 pad;
};

struct autopsy_event {
	__u64 time_ns;  // bpf_ktime_get_ns(), the same clock as CLOCK_MONOTONIC
	__u32 type;     // enum autopsy_event_type
	__u16 cpu;
	__u16 prev_state;  // EV_SWITCH: raw kernel state bits of `task`

	struct autopsy_task task;
	// EV_SWITCH: the thread that got the CPU.
	// EV_NEW:    the creator.
	// EV_WAKEUP: the thread that was on the CPU where the wakeup was issued.
	//            That is the waker, unless an interrupt did the waking; then
	//            it is only a bystander (bugs.md, B15). tid 0 = CPU was idle,
	//            or the waker is unknown if comm is empty.
	struct autopsy_task other;

	// The kernel sometimes books a change at an older time than it happened
	// (bugs.md, B37). These are our time minus the kernel's, lowest 32 bits. The
	// two clocks start at different points, so only the difference between two of
	// them means anything. Used for nothing but the check against the kernel.
	__u32 kernel_lag_ns;  // EV_SWITCH, EV_WAKEUP, EV_NEW: for `task`
	union {
		__u32 other_lag_ns;  // EV_SWITCH: for `other`
		__u32 inner_tid;     // EV_EXEC, EV_NEW: `task`'s id as seen inside WSL
	};
	// EV_SWITCH: 1 = interrupted while running kernel code. A thread whose turn
	// ends while it runs its own code has 0, so 0 does not mean it volunteered.
	__u8 preempt;
	__u8 runnable;     // EV_SWITCH: 1 = `task` is still on the run queue
	// EV_NEW, EV_WAKEUP, EV_MOVE: the CPU `task` now queues for, and the thread
	// that had it at that moment (tid 0 = it was idle). Also in EV_RESUME.
	__u16 queue_cpu;
	// EV_SWITCH: 1 = `task` goes to sleep and the kernel says it waits for a disk.
	__u8 waits_for_disk;
	__u8 pad[3];
	union {
		struct autopsy_task running;
		// EV_SWITCH, when `task` goes to sleep in a call on a socket. EV_RESEND.
		struct autopsy_peer peer;
	};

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
		// EV_SWITCH, when `task` goes to sleep: the call it sleeps in.
		// EV_WAKEUP: the call `other` was in when it did the waking.
		struct autopsy_call call;
		// EV_PAUSE, EV_RESUME: which control group; only good for comparing.
		__u64 group;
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
