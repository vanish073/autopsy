// Autopsy's kernel side: the scheduler probes and the request probes.
//
// The scheduler probes run for EVERY thread on the machine, so each one first
// asks "is this my target?" and returns at once if not.

#include "vmlinux.h"
#include <bpf/bpf_core_read.h>
#include <bpf/bpf_endian.h>
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>

#include "events.h"

// ---- settings written by the collector before the program is loaded --------
// `const volatile` puts them in read-only memory: the verifier treats them as
// constants, and nothing can change them afterwards.
const volatile __u32 wanted_tgid;  // the target's process id, as seen in WSL
const volatile __u64 pidns_dev;    // which PID namespace that id belongs to
const volatile __u64 pidns_ino;
const volatile __u64 wake_at_bytes = 1024 * 1024;  // see send()

// ---- state -----------------------------------------------------------------
__u32 target_tgid;  // the same process, as a global id. 0 until it starts.
__u64 dropped;      // events lost because the ring buffer was full

// The ring buffer: one queue shared by all CPUs, read in order by the collector.
struct {
	__uint(type, BPF_MAP_TYPE_RINGBUF);
	__uint(max_entries, 4 * 1024 * 1024);  // bytes; a power of two
} events SEC(".maps");

// What we remember about each of our threads. The kernel keeps it with the thread
// itself, so finding it takes no search, and CPUs never fight over a shared table.
struct thread_note {
	// Who is waking it. Filled by sched_waking, used by sched_wakeup a moment later.
	struct autopsy_task waker;
	struct autopsy_call waker_call;
	__u32 has_waker;
	// Where it waits for a CPU: the CPU's number plus 1, or 0 if it does not wait.
	__u32 queued_on;
};
struct {
	__uint(type, BPF_MAP_TYPE_TASK_STORAGE);
	__uint(map_flags, BPF_F_NO_PREALLOC);  // the kernel insists
	__type(key, int);
	__type(value, struct thread_note);
} threads SEC(".maps");

// The TCP connections our threads have waited on. A packet is sent again from a
// timer, while some unrelated thread is running, so the connection is the only
// link to us. The oldest ones are forgotten when the map is full.
struct {
	__uint(type, BPF_MAP_TYPE_LRU_HASH);
	__uint(max_entries, 16384);
	__type(key, __u64);
	__type(value, __u8);
} connections SEC(".maps");

// How many of our threads wait for each CPU. While one waits, every switch on that
// CPU is of interest: it shows who was served instead.
#define MAX_CPUS 512  // a power of two
__u32 queue_length[MAX_CPUS];
__u32 paused[MAX_CPUS];  // how many of our control groups are paused there

// The control groups whose quota applies to the target: its own and all those
// above it. The value tells the current ones from those before the last exec.
#define MAX_GROUP_DEPTH 16
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 256);
	__type(key, __u64);
	__type(value, __u32);
} groups SEC(".maps");
__u32 groups_version;

// ---- helpers ---------------------------------------------------------------
// The kernel's structures are read directly, like ordinary memory, wherever the
// verifier knows the type of a pointer: that is one instruction. (A bad address
// then reads as 0.) bpf_probe_read_kernel() is a whole function call each time; it
// is left for tables of pointers, where the verifier loses track. This tells it
// what such a pointer points to.
extern void *bpf_rdonly_cast(const void *object, __u32 type) __ksym;
#define KNOWN_AS(type, pointer) ((type *)bpf_rdonly_cast(pointer, bpf_core_type_id_kernel(type)))

static __always_inline bool is_target(struct task_struct *task)
{
	// The idle threads have tgid 0, so "not started yet" must not match 0.
	return target_tgid && task->tgid == target_tgid;
}

// A name is 16 bytes, filled up with zeros: two reads.
static __always_inline void copy_name(char *out, struct task_struct *task)
{
	((__u64 *)out)[0] = ((__u64 *)task->comm)[0];
	((__u64 *)out)[1] = ((__u64 *)task->comm)[1];
}

static __always_inline void describe(struct autopsy_task *out, struct task_struct *task)
{
	out->tid = task->pid;  // the kernel calls a thread id "pid"
	out->tgid = task->tgid;
	copy_name(out->comm, task);
}

static __always_inline struct thread_note *note_of(struct task_struct *task)
{
	return bpf_task_storage_get(&threads, task, NULL, 0);
}

// For a new thread: makes the note. All the others only look it up, which cannot fail.
static __always_inline struct thread_note *new_note(struct task_struct *task)
{
	struct thread_note *note =
		bpf_task_storage_get(&threads, task, NULL, BPF_LOCAL_STORAGE_GET_F_CREATE);

	if (!note)
		__sync_fetch_and_add(&dropped, 1);  // makes the run INCOMPLETE
	return note;
}

static __always_inline void joins_queue(struct thread_note *note, __u32 cpu)
{
	// It may be there already: it was woken twice.
	if (note && __sync_val_compare_and_swap(&note->queued_on, 0, cpu + 1) == 0)
		__sync_fetch_and_add(&queue_length[cpu & (MAX_CPUS - 1)], 1);
}

static __always_inline void leaves_queue(struct thread_note *note)
{
	__u32 cpu;

	if (!note || !note->queued_on)
		return;
	cpu = __sync_lock_test_and_set(&note->queued_on, 0);
	if (cpu)
		__sync_fetch_and_add(&queue_length[(cpu - 1) & (MAX_CPUS - 1)], -1);
}

// Who has `cpu` right now? Each control group has one queue per CPU, and each of
// those points to the CPU's main queue, which knows.
static __always_inline void describe_running(struct autopsy_event *e, struct cfs_rq *queue)
{
	struct rq *main_queue = queue->rq;

	e->queue_cpu = main_queue->cpu;
	describe(&e->running, main_queue->curr);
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

static __always_inline void describe_socket(struct autopsy_peer *out, struct sock *sk)
{
	out->socket = (__u64)sk;
	out->family = sk->__sk_common.skc_family;
	if (out->family != 2 /* AF_INET */ && out->family != 10 /* AF_INET6 */)
		return;
	out->port = bpf_ntohs(sk->__sk_common.skc_dport);
	if (out->family == 2)
		out->address = sk->__sk_common.skc_daddr;
	out->is_tcp = sk->sk_protocol == 6 /* IPPROTO_TCP */;
	if (out->is_tcp)
		out->resends = KNOWN_AS(struct tcp_sock, sk)->total_retrans;
}

// If `task` sleeps in a call that works on one socket, say which. The call's
// first argument is the number of an open file; the thread's table of open files
// leads from there to the socket. read() and write() also work on other files.
static __always_inline void describe_peer(struct autopsy_peer *out, struct task_struct *task,
					  __s32 call, __u64 number)
{
	struct fdtable *table;
	struct file *file = NULL;
	struct sock *sk;
	__u8 yes = 1;
	__u64 key;

	switch (call) {
	case 0: case 1: case 19: case 20:    // read, write, readv, writev
	case 42: case 43: case 288:          // connect, accept, accept4
	case 44: case 45: case 46: case 47:  // sendto, recvfrom, sendmsg, recvmsg
	case 299: case 307:                  // recvmmsg, sendmmsg
		break;
	default:
		return;
	}
	number = (__u32)number;
	table = task->files->fdt;
	if (number >= table->max_fds)
		return;
	bpf_probe_read_kernel(&file, sizeof(file), &table->fd[number]);
	file = KNOWN_AS(struct file, file);
	if ((file->f_inode->i_mode & 0170000) != 0140000)
		return;  // not a socket
	sk = KNOWN_AS(struct socket, file->private_data)->sk;
	if (!sk)
		return;
	describe_socket(out, sk);
	if (out->is_tcp) {
		key = out->socket;
		// Adding to this kind of map is slow and looking is not, and nearly
		// always the connection is there already.
		if (!bpf_map_lookup_elem(&connections, &key))
			bpf_map_update_elem(&connections, &key, &yes, BPF_ANY);
	}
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
// `now` is the time the event happened. Every probe reads the clock before it
// does anything else: notes and reserving take time, up to microseconds when
// several CPUs do it at once, and that would be charged to the wrong state (B20).
static __always_inline struct autopsy_event *new_event(__u32 type, __u64 now)
{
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

// Hand the record over, normally without waking the collector: it looks by itself
// many times a second. Waking it for each event would be worse than slow. If it
// wakes on the CPU of the thread we watch, it pushes that thread off; that is a
// new event, which wakes it again, and so on (bugs.md, B25). Only when the buffer
// fills up faster than expected is it called at once.
static __always_inline void send(struct autopsy_event *e)
{
	__u64 waiting = bpf_ringbuf_query(&events, BPF_RB_AVAIL_DATA);

	bpf_ringbuf_submit(e, waiting >= wake_at_bytes ? BPF_RB_FORCE_WAKEUP : BPF_RB_NO_WAKEUP);
}

// ---- probes ----------------------------------------------------------------

static __always_inline void note_groups(struct task_struct *task)
{
	struct task_group *group = BPF_CORE_READ(task, sched_task_group);
	__u32 version = ++groups_version;

	for (int i = 0; i < MAX_GROUP_DEPTH && group; i++) {
		__u64 key = (__u64)group;

		bpf_map_update_elem(&groups, &key, &version, BPF_ANY);
		group = BPF_CORE_READ(group, parent);
	}
}

// The target program starts. This runs in the target's own context, the one
// place where the kernel can translate the id we were given into a global one.
SEC("tp_btf/sched_process_exec")
int BPF_PROG(on_exec, struct task_struct *task, pid_t old_pid, struct linux_binprm *bprm)
{
	struct bpf_pidns_info ns = {};
	__u64 now = bpf_ktime_get_ns();
	struct autopsy_event *e;

	if (is_target(task)) {
		// A wrapper such as systemd-run or taskset has become the real
		// program, possibly in another control group.
		note_groups(task);
		return 0;
	}
	if (target_tgid)
		return 0;  // already found
	// Fails for a process in another namespace, which cannot be the target.
	if (bpf_get_ns_current_pid_tgid(pidns_dev, pidns_ino, &ns, sizeof(ns)))
		return 0;
	if (ns.tgid != wanted_tgid)
		return 0;
	target_tgid = task->tgid;
	note_groups(task);
	new_note(task);

	e = new_event(EV_EXEC, now);
	if (!e)
		return 0;
	describe(&e->task, task);
	e->inner_tid = ns.pid;
	send(e);
	return 0;
}

SEC("tp_btf/sched_wakeup_new")
int BPF_PROG(on_wakeup_new, struct task_struct *task)
{
	struct autopsy_event *e;
	__u64 now;

	if (!is_target(task))
		return 0;
	now = bpf_ktime_get_ns();
	joins_queue(new_note(task), task->thread_info.cpu);
	e = new_event(EV_NEW, now);
	if (!e)
		return 0;
	describe_running(e, task->se.cfs_rq);
	describe(&e->task, task);
	describe(&e->other, bpf_get_current_task_btf());
	e->inner_tid = inner_tid(task);
	e->kernel_lag_ns = now - task->sched_info.last_queued;
	send(e);
	return 0;
}

// One event covers both threads: the one leaving and the one arriving.
SEC("tp_btf/sched_switch")
int BPF_PROG(on_switch, bool preempt, struct task_struct *prev, struct task_struct *next,
	     unsigned int prev_state)
{
	__u32 cpu = bpf_get_smp_processor_id() & (MAX_CPUS - 1);
	struct autopsy_event *e;
	__u64 now;

	// Strangers matter only while one of ours waits here. While ours are
	// paused, the quota is to blame, whoever runs.
	if (!is_target(prev) && !is_target(next) && (!queue_length[cpu] || paused[cpu]))
		return 0;
	now = bpf_ktime_get_ns();
	if (is_target(prev)) {
		struct thread_note *note = note_of(prev);

		leaves_queue(note);  // it was running; clears a stale note
		if (prev->on_rq)
			joins_queue(note, cpu);
	}
	if (is_target(next))
		leaves_queue(note_of(next));
	e = new_event(EV_SWITCH, now);
	if (!e)
		return 0;
	describe(&e->task, prev);
	describe(&e->other, next);
	e->prev_state = prev_state;
	e->kernel_lag_ns = now - prev->se.exec_start;
	e->other_lag_ns = now - next->se.exec_start;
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
		e->waits_for_disk = BPF_CORE_READ_BITFIELD(prev, in_iowait);  // one bit: needs the macro
		// Not for strangers: their connections are none of our business.
		if (is_target(prev))
			describe_peer(&e->peer, prev, e->call.number, e->call.arg0);
	}
	send(e);
	return 0;
}

// sched_waking runs where the wakeup was issued, so "current" is the waker. But
// it can fire before the sleeper has finished leaving its CPU, so it only takes
// a note here.
SEC("tp_btf/sched_waking")
int BPF_PROG(on_waking, struct task_struct *task)
{
	struct task_struct *waker;
	struct thread_note *note;

	if (!is_target(task))
		return 0;
	note = note_of(task);
	if (!note)
		return 0;
	waker = bpf_get_current_task_btf();
	describe(&note->waker, waker);
	note->waker_call = (struct autopsy_call){};  // the last one's arguments
	describe_call(&note->waker_call, waker);
	note->has_waker = 1;
	return 0;
}

// sched_wakeup fires when the thread is really runnable again. It may run on
// another CPU, where "current" is meaningless, so the waker comes from the note.
SEC("tp_btf/sched_wakeup")
int BPF_PROG(on_wakeup, struct task_struct *task)
{
	struct thread_note *note;
	struct autopsy_event *e;
	__u64 now;

	if (!is_target(task))
		return 0;
	now = bpf_ktime_get_ns();
	note = note_of(task);
	// A thread woken just before it fell asleep is still on its CPU.
	if (!task->on_cpu)
		joins_queue(note, task->thread_info.cpu);
	e = new_event(EV_WAKEUP, now);
	if (e) {
		describe(&e->task, task);
		describe_running(e, task->se.cfs_rq);
		e->kernel_lag_ns = now - task->sched_info.last_queued;
		e->call.number = AUTOPSY_NO_CALL;
		if (note && note->has_waker) {
			e->other = note->waker;
			e->call = note->waker_call;
		}
		send(e);
	}
	if (note)
		note->has_waker = 0;
	return 0;
}

// The kernel moves a waiting thread to another CPU. It also calls this for a
// thread that is just being woken; that one is not in a queue yet, and the
// wakeup event will say where it went.
SEC("tp_btf/sched_migrate_task")
int BPF_PROG(on_move, struct task_struct *task, int new_cpu)
{
	struct thread_note *note;
	struct cfs_rq *queue = NULL;
	struct autopsy_event *e;
	__u64 now;

	if (!is_target(task) || !task->on_rq || task->on_cpu)
		return 0;
	now = bpf_ktime_get_ns();
	note = note_of(task);
	leaves_queue(note);
	joins_queue(note, new_cpu);
	e = new_event(EV_MOVE, now);
	if (!e)
		return 0;
	describe(&e->task, task);
	// The thread itself still points to its old queue.
	bpf_probe_read_kernel(&queue, sizeof(queue), &task->sched_task_group->cfs_rq[new_cpu]);
	describe_running(e, KNOWN_AS(struct cfs_rq, queue));
	send(e);
	return 0;
}

// ---- CPU quota -------------------------------------------------------------
// A control group may use only so much CPU time per period. When it has used it
// up, the kernel pauses the group's queue on each CPU until the next period.
// The threads in it stay "runnable"; they are just not picked.
static __always_inline void quota_event(__u32 type, struct cfs_rq *queue)
{
	__u64 group = (__u64)queue->tg;
	__u32 *version = bpf_map_lookup_elem(&groups, &group);
	__u32 cpu = queue->rq->cpu;  // not always the one we run on
	__u32 *depth = &paused[cpu & (MAX_CPUS - 1)];
	__u64 now = bpf_ktime_get_ns();
	struct autopsy_event *e;

	if (!version || *version != groups_version)
		return;  // some other program's quota
	if (type == EV_PAUSE)
		__sync_fetch_and_add(depth, 1);
	else if (*depth)  // 0 if the pause began before the target did
		__sync_fetch_and_add(depth, -1);
	e = new_event(type, now);
	if (!e)
		return;
	e->cpu = cpu;
	e->group = group;
	if (type == EV_RESUME)
		describe_running(e, queue);
	send(e);
}

// After the function: it may find some quota left after all and not pause.
SEC("fexit/throttle_cfs_rq")
int BPF_PROG(on_pause, struct cfs_rq *queue)
{
	if (queue->throttled)
		quota_event(EV_PAUSE, queue);
	return 0;
}

// Before the function: afterwards it no longer says whether it was paused.
SEC("fentry/unthrottle_cfs_rq")
int BPF_PROG(on_resume, struct cfs_rq *queue)
{
	if (queue->throttled)
		quota_event(EV_RESUME, queue);
	return 0;
}

// ---- network ---------------------------------------------------------------
// TCP got no answer in time and sends a packet again.
SEC("tp_btf/tcp_retransmit_skb")
int BPF_PROG(on_resend, struct sock *sk)
{
	__u64 now = bpf_ktime_get_ns();
	__u64 key = (__u64)sk;
	struct autopsy_event *e;

	if (!bpf_map_lookup_elem(&connections, &key))
		return 0;
	e = new_event(EV_RESEND, now);
	if (!e)
		return 0;
	describe_socket(&e->peer, sk);
	send(e);
	return 0;
}

// The connection is gone. The kernel may use its address for the next one, which
// need not be ours.
SEC("tp_btf/tcp_destroy_sock")
int BPF_PROG(on_socket_gone, struct sock *sk)
{
	__u64 key = (__u64)sk;

	bpf_map_delete_elem(&connections, &key);
	return 0;
}

SEC("tp_btf/sched_process_exit")
int BPF_PROG(on_exit, struct task_struct *task)
{
	__u64 now = bpf_ktime_get_ns();
	struct autopsy_event *e;

	if (!is_target(task))
		return 0;
	e = new_event(EV_EXIT, now);
	if (!e)
		return 0;
	describe(&e->task, task);
	send(e);
	return 0;
}

// ---- request boundaries ----------------------------------------------------
// The collector attaches these two to request_start(id) and request_end(id) in
// the target's own program file. A uprobe replaces the function's first
// instruction with a trap, so each call costs a trip into the kernel.
static __always_inline int request_event(__u32 type, __u64 id)
{
	struct task_struct *task = bpf_get_current_task_btf();
	__u64 now = bpf_ktime_get_ns();
	struct autopsy_event *e;

	// Another process may be running the same program file.
	if (!is_target(task))
		return 0;
	e = new_event(type, now);
	if (!e)
		return 0;
	describe(&e->task, task);
	e->request_id = id;
	e->lost_so_far = dropped;
	send(e);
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
