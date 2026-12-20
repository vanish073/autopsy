// Names for the system calls a server is likely to sleep in (x86-64), and the
// few facts about `futex` that Autopsy relies on.
#pragma once

#include <arpa/inet.h>
#include <linux/futex.h>
#include <sys/syscall.h>

#include <string>

#include "events.h"

namespace autopsy {

inline std::string call_name(int number) {
    switch (number) {
    case AUTOPSY_NO_CALL: return "no system call";
    case SYS_read: return "read";
    case SYS_write: return "write";
    case SYS_readv: return "readv";
    case SYS_writev: return "writev";
    case SYS_pread64: return "pread";
    case SYS_pwrite64: return "pwrite";
    case SYS_poll: return "poll";
    case SYS_ppoll: return "ppoll";
    case SYS_select: return "select";
    case SYS_pselect6: return "pselect";
    case SYS_epoll_wait: return "epoll_wait";
    case SYS_epoll_pwait: return "epoll_pwait";
    case SYS_accept: return "accept";
    case SYS_accept4: return "accept4";
    case SYS_connect: return "connect";
    case SYS_sendto: return "send";
    case SYS_recvfrom: return "recv";
    case SYS_sendmsg: return "sendmsg";
    case SYS_recvmsg: return "recvmsg";
    case SYS_fsync: return "fsync";
    case SYS_fdatasync: return "fdatasync";
    case SYS_sync: return "sync";
    case SYS_syncfs: return "syncfs";
    case SYS_msync: return "msync";
    case SYS_sync_file_range: return "sync_file_range";
    case SYS_open: return "open";
    case SYS_openat: return "openat";
    case SYS_close: return "close";
    case SYS_futex: return "futex";
    case SYS_nanosleep: return "nanosleep";
    case SYS_clock_nanosleep: return "clock_nanosleep";
    case SYS_wait4: return "wait4";
    case SYS_mmap: return "mmap";
    case SYS_munmap: return "munmap";
    case SYS_mprotect: return "mprotect";
    case SYS_madvise: return "madvise";
    case SYS_fadvise64: return "fadvise";
    case SYS_sched_yield: return "sched_yield";
    case SYS_sched_setaffinity: return "sched_setaffinity";
    case SYS_clone: return "clone";
    case SYS_clone3: return "clone3";
    case SYS_execve: return "execve";
    case SYS_exit: return "exit";
    case SYS_exit_group: return "exit_group";
    default: return "system call " + std::to_string(number);
    }
}

// Calls that do nothing but wait until data has reached the disk. Time blocked in
// one of them is disk time even when the kernel's own "waits for a disk" flag is
// off: part of it is spent waiting for the file system's journal, which is
// written by another thread.
inline bool saves_to_disk(int number) {
    return number == SYS_fsync || number == SYS_fdatasync || number == SYS_sync || number == SYS_syncfs ||
           number == SYS_msync || number == SYS_sync_file_range;
}

// What a thread waits for on a socket: "waiting for ...".
inline std::string peer_name(const autopsy_peer &p) {
    if (p.family == AF_UNIX) return "another program, on a local socket";
    if (p.family != AF_INET && p.family != AF_INET6) return "data on a socket";
    if (p.port == 0) return "somebody to connect";
    if (p.family == AF_INET6) return "port " + std::to_string(p.port) + " over the network (IPv6)";
    char text[INET_ADDRSTRLEN] = "?";
    const in_addr address{p.address};
    inet_ntop(AF_INET, &address, text, sizeof text);
    return std::string(text) + ":" + std::to_string(p.port) + " over the network";
}

inline unsigned futex_command(const autopsy_call &c) {
    return c.arg1 & ~static_cast<unsigned>(FUTEX_PRIVATE_FLAG | FUTEX_CLOCK_REALTIME);
}

// Is this a thread waiting for a pthread mutex (which is what std::mutex is)?
//
// glibc marks a mutex that has waiters with the value 2, and waits with a plain
// FUTEX_WAIT for exactly that value, without a timeout. Condition variables,
// semaphores and joins use FUTEX_WAIT_BITSET instead. This is knowledge about
// glibc, not a promise of the kernel, so the testbed checks it with both a
// mutex and a condition variable. Code that calls std::atomic<int>::wait(2)
// would look the same.
inline bool waits_for_mutex(const autopsy_call &c) {
    return c.number == SYS_futex && futex_command(c) == FUTEX_WAIT && c.arg2 == 2 && !c.has_arg3;
}

// Is this a thread waking others that sleep on `address`?
inline bool wakes_address(const autopsy_call &c, __u64 address) {
    return c.number == SYS_futex && futex_command(c) == FUTEX_WAKE && c.arg0 == address;
}

// Unlocking a mutex wakes exactly one waiter.
inline bool unlocks_mutex(const autopsy_call &c, __u64 address) { return wakes_address(c, address) && c.arg2 == 1; }

}  // namespace autopsy
