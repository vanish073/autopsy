// Shift 0 warm-up: count context switches per CPU.
//
// This file is compiled to BPF bytecode and runs INSIDE the kernel, once for
// every context switch on the machine. It is not a normal C program: there is
// no main, no libc, and the kernel's verifier must prove it safe before it is
// allowed to run.

#include "vmlinux.h"            // every kernel type, generated from BTF
#include <bpf/bpf_helpers.h>    // SEC(), map macros, helper declarations
#include <bpf/bpf_tracing.h>    // BPF_PROG()

// A map is memory shared between this kernel program and user space.
// PERCPU_ARRAY: each CPU gets its own private copy of the value, so two CPUs
// switching at the same instant never touch the same counter. No locks, no
// atomics, no cache line bouncing between cores.
struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, 1);
	__type(key, __u32);
	__type(value, __u64);
} switches SEC(".maps");

// SEC() names the ELF section, and the section name tells libbpf what kind of
// program this is and where to attach it:
//   tp_btf        a tracepoint whose arguments are typed kernel pointers
//   sched_switch  the tracepoint the scheduler fires on every context switch
//
// The arguments are the tracepoint's own: the thread leaving the CPU (prev)
// and the thread getting it (next). Unused here; Shift 2 reads them.
SEC("tp_btf/sched_switch")
int BPF_PROG(on_switch, bool preempt, struct task_struct *prev,
	     struct task_struct *next, unsigned int prev_state)
{
	__u32 key = 0;
	__u64 *count = bpf_map_lookup_elem(&switches, &key);

	// The lookup can return NULL. Key 0 of a one-entry array always exists,
	// but the verifier does not reason about that: it sees a pointer that
	// might be NULL and refuses the program unless it is checked.
	if (count)
		(*count)++;
	return 0;
}

// Helpers used by tracing programs are GPL-only; the kernel checks this string.
char LICENSE[] SEC("license") = "GPL";
