// Autopsy's kernel side: the scheduler probes and the request probes.
//
// The scheduler probes run for EVERY thread on the machine, so each one first
// asks "is this my target?" and returns at once if not.

#include "vmlinux.h"
#include <bpf/bpf_core_read.h>
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>

#include "events.h"

// ---- settings written by the collector before the program is loaded --------
// `const volatile` puts them in read-only memory: the verifier treats them as
// constants, and nothing can change them afterwards.
const volatile __u32 wanted_tgid;  // the target's process id, as seen in WSL
const volatile __u64 pidns_dev;    // which PID namespace that id belongs to
const volatile __u64 pidns_ino;

// ---- state -----------------------------------------------------------------
__u32 target_tgid;  // the same process, as a global id. 0 until it starts.
__u64 dropped;      // events lost because the ring buffer was full

// The ring buffer: one queue shared by all CPUs, read in order by the collector.
struct {
	__uint(type, BPF_MAP_TYPE_RINGBUF);
	__uint(max_entries, 4 * 1024 * 1024);  // bytes; a power of two
} events SEC(".maps");

// Sleeping thread -> who is waking it. Filled by sched_waking, emptied by
// sched_wakeup a moment later.
struct waker_note {
	struct autopsy_task task;
	struct autopsy_call call;
};
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 16384);
	__type(key, __u32);
	__type(value, struct waker_note);
} wakers SEC(".maps");

// ---- helpers ---------------------------------------------------------------
static __always_inline bool is_target(struct task_struct *task)
{
	// The idle threads have tgid 0, so "not started yet" must not match 0.
	return target_tgid && task->tgid == target_tgid;
}

static __always_inline void describe(struct autopsy_task *out, struct task_struct *task)
{
	out->tid = task->pid;  // the kernel calls a thread id "pid"
	out->tgid = task->tgid;
	bpf_probe_read_kernel_str(out->comm, sizeof(out->comm), task->comm);
}

#define PF_KTHREAD 0x00200000

// Which system call is the thread inside? On entry the kernel saves the user's
// registers at the top of the thread's kernel stack, and they stay there until
// the call returns. orig_ax holds the call's number, or -1 if the thread came
// in some other way (a page fault, an interrupt).
static __always_inline void describe_call(struct autopsy_call *out, struct task_struct *task)
{
	struct pt_regs *regs;

	out->number = AUTOPSY_NO_CALL;
	if (task->flags & PF_KTHREAD)
		return;  // a kernel thread has no user registers
	regs = (struct pt_regs *)bpf_task_pt_regs(task);
	out->number = (__s32)regs->orig_ax;
	out->arg0 = regs->di;
	out->arg1 = (__u32)regs->si;
	out->arg2 = (__u32)regs->dx;
	out->has_arg3 = regs->r10 != 0;
}

// The thread's id in its own PID namespace, which is what programs inside WSL
// see. numbers[0] is the global id; the last entry is the innermost one.
static __always_inline __u32 inner_tid(struct task_struct *task)
{
	struct pid *pid = BPF_CORE_READ(task, thread_pid);
	unsigned int level = BPF_CORE_READ(pid, level);
	struct upid upid = {};

	bpf_core_read(&upid, sizeof(upid), &pid->numbers[level]);
	return upid.nr;
}

// Reserve a record in the ring buffer. Every reserved record must be submitted;
// the verifier refuses a program that could forget one.
//
// The clock is read first. Reserving can take microseconds when several CPUs do
// it at once, and that would count as time the thread did not spend (B20).
static __always_inline struct autopsy_event *new_event(__u32 type)
{
	__u64 now = bpf_ktime_get_ns();
	struct autopsy_event *e = bpf_ringbuf_reserve(&events, sizeof(*e), 0);

	if (!e) {
		__sync_fetch_and_add(&dropped, 1);
		return NULL;
	}
	// Reserved memory holds leftovers from older records.
	__builtin_memset(e, 0, sizeof(*e));
	e->time_ns = now;
	e->type = type;
	e->cpu = bpf_get_smp_processor_id();
	return e;
}

// ---- probes ----------------------------------------------------------------

// The target program starts. This runs in the target's own context, the one
// place where the kernel can translate the id we were given into a global one.
SEC("tp_btf/sched_process_exec")
int BPF_PROG(on_exec, struct task_struct *task, pid_t old_pid, struct linux_binprm *bprm)
{
	struct bpf_pidns_info ns = {};
	struct autopsy_event *e;

	if (target_tgid)
		return 0;  // already found
	// Fails for a process in another namespace, which cannot be the target.
	if (bpf_get_ns_current_pid_tgid(pidns_dev, pidns_ino, &ns, sizeof(ns)))
		return 0;
	if (ns.tgid != wanted_tgid)
		return 0;
	target_tgid = task->tgid;

	e = new_event(EV_EXEC);
	if (!e)
		return 0;
	describe(&e->task, task);
	e->inner_tid = ns.pid;
	bpf_ringbuf_submit(e, 0);
	return 0;
}

SEC("tp_btf/sched_wakeup_new")
int BPF_PROG(on_wakeup_new, struct task_struct *task)
{
	struct autopsy_event *e;

	if (!is_target(task))
		return 0;
	e = new_event(EV_NEW);
	if (!e)
		return 0;
	describe(&e->task, task);
	describe(&e->other, bpf_get_current_task_btf());
	e->inner_tid = inner_tid(task);
	bpf_ringbuf_submit(e, 0);
	return 0;
}

// One event covers both threads: the one leaving and the one arriving.
SEC("tp_btf/sched_switch")
int BPF_PROG(on_switch, bool preempt, struct task_struct *prev, struct task_struct *next,
	     unsigned int prev_state)
{
	struct autopsy_event *e;

	if (!is_target(prev) && !is_target(next))
		return 0;
	e = new_event(EV_SWITCH);
	if (!e)
		return 0;
	describe(&e->task, prev);
	describe(&e->other, next);
	e->prev_state = prev_state;
	e->preempt = preempt;
	// "Did it go to sleep?" is answered by the run queue, not by prev_state.
	// A thread about to sleep that has a signal waiting keeps running, yet
	// prev_state still says "sleeping".
	e->runnable = prev->on_rq != 0;
	if (prev_state & AUTOPSY_STATE_DEAD) {
		e->kernel_on_cpu_ns = prev->se.sum_exec_runtime;
		e->kernel_runnable_ns = prev->sched_info.run_delay;
		e->kernel_turns = prev->sched_info.pcount;
	} else if (!e->runnable) {
		describe_call(&e->call, prev);
	}
	bpf_ringbuf_submit(e, 0);
	return 0;
}

// sched_waking runs where the wakeup was issued, so "current" is the waker. But
// it can fire before the sleeper has finished leaving its CPU, so it only takes
// a note here.
SEC("tp_btf/sched_waking")
int BPF_PROG(on_waking, struct task_struct *task)
{
	struct waker_note note = {};
	struct task_struct *waker;
	__u32 tid;

	if (!is_target(task))
		return 0;
	tid = task->pid;
	waker = bpf_get_current_task_btf();
	describe(&note.task, waker);
	describe_call(&note.call, waker);
	bpf_map_update_elem(&wakers, &tid, &note, BPF_ANY);
	return 0;
}

// sched_wakeup fires when the thread is really runnable again. It may run on
// another CPU, where "current" is meaningless, so the waker comes from the note.
SEC("tp_btf/sched_wakeup")
int BPF_PROG(on_wakeup, struct task_struct *task)
{
	struct autopsy_event *e;
	struct waker_note *waker;
	__u32 tid;

	if (!is_target(task))
		return 0;
	e = new_event(EV_WAKEUP);
	tid = task->pid;
	waker = bpf_map_lookup_elem(&wakers, &tid);
	if (e) {
		describe(&e->task, task);
		e->call.number = AUTOPSY_NO_CALL;
		if (waker) {
			e->other = waker->task;
			e->call = waker->call;
		}
		bpf_ringbuf_submit(e, 0);
	}
	bpf_map_delete_elem(&wakers, &tid);
	return 0;
}

SEC("tp_btf/sched_process_exit")
int BPF_PROG(on_exit, struct task_struct *task)
{
	struct autopsy_event *e;

	if (!is_target(task))
		return 0;
	e = new_event(EV_EXIT);
	if (!e)
		return 0;
	describe(&e->task, task);
	bpf_ringbuf_submit(e, 0);
	return 0;
}

// ---- request boundaries ----------------------------------------------------
// The collector attaches these two to request_start(id) and request_end(id) in
// the target's own program file. A uprobe replaces the function's first
// instruction with a trap, so each call costs a trip into the kernel.
static __always_inline int request_event(__u32 type, __u64 id)
{
	struct task_struct *task = bpf_get_current_task_btf();
	struct autopsy_event *e;

	// Another process may be running the same program file.
	if (!is_target(task))
		return 0;
	e = new_event(type);
	if (!e)
		return 0;
	describe(&e->task, task);
	e->request_id = id;
	e->lost_so_far = dropped;
	bpf_ringbuf_submit(e, 0);
	return 0;
}

SEC("uprobe")
int BPF_UPROBE(on_request_start, __u64 id)
{
	return request_event(EV_REQ_START, id);
}

SEC("uprobe")
int BPF_UPROBE(on_request_end, __u64 id)
{
	return request_event(EV_REQ_END, id);
}

char LICENSE[] SEC("license") = "GPL";
