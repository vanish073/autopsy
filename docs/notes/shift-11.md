# Shift 11 — Network and page faults

**Result: passed, 2026-12-20. This completes M3: every line of the ledger has
been filled by a fault made for it.**

## Why a lost packet costs so much

TCP promises that everything arrives. It keeps each packet until the other side
confirms it. If no answer comes, it sends the packet again. When only one small
message is under way there is nothing else to hint at the loss, so it has to wait
for a timer: usually 0.2 seconds, and twice as long after each further try. One
lost packet can turn a request of 4 ms into one of 200.

The trap: that timer does not run in your thread. Your thread is asleep, and the
kernel does the work while some stranger happens to be running. "Who is running
now?" gives the wrong answer. Only the connection links the packet to the request.

A page fault is different: no call at all. The program reads a variable, the
memory behind it is still on the disk, and the thread sleeps until it is loaded.

## Happened

Packet loss: a server asks a second server; 5% of all packets vanish. Ten runs:

| | |
|---|---|
| slow requests | 3,678, the number of resends right in all of them |
| of these with a resend | 317, all found |
| all resends on the server's connections | 1,037 by Autopsy, 1,037 by the kernel |
| of these while no thread was waiting there | 111 |
| waits of 1 ms or more within 10% | 3,634 of 3,635 |

Page faults: with the final version 141 of 142 waits within 10%, all of it
together +0.58%. The older faults were repeated with the new probes (save, lock,
signal, quota, neighbour, `storm`, `pattern`) and still behave as before.

## What went wrong on the way

- Waits outside a system call are not all for the disk (B34).
- Other programs' resends were counted as ours (B39).
- Three of the mistakes were in the measuring, not in Autopsy (B35, B40, B41).
- A few threads per run still disagree with the kernel by 1 to 4 ms, and the cause
  is not known (B37). Look at it before Shift 12, on a quiet machine.

## Known limits

- Servers that watch many connections at once, with `epoll`, show only the name of
  the call (B36).
- If the *other* side has to send again, Autopsy shows the long wait but not why:
  that happens in another program.
- "Sent again" does not prove that the packet was lost. The answer may have been.

## Run it again

The lost packets stay inside a private network; the normal one is not touched.

    sudo tools/lossy_net.sh up 5
    alias inside='sudo tools/lossy_net.sh run'
    inside build/server --port 7272 --work-us 3000 --until-idle &
    (sleep 2; inside build/loadgen --rate 100 --seconds 6) &
    inside build/autopsy -t 1 -c /tmp/slow.csv -- build/server --until-idle \
        --inject call@60% --truth /tmp/truth.csv | tee /tmp/out.txt
    tools/check_resends.py /tmp/truth.csv /tmp/slow.csv /tmp/out.txt
    tools/check_disk.py /tmp/truth.csv /tmp/slow.csv network_ns
    sudo tools/lossy_net.sh down

For page faults use `--inject pagefault@40%` without the private network, and
`tools/check_disk.py /tmp/truth.csv /tmp/slow.csv page_fault_ns+no_call_ns`.

## What I now believe

_Your sentence: why can't "which thread is running now?" tell you whose packet was sent again?_
