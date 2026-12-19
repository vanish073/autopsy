# Shift 0 — Workbench

**Expected:** about 50,000 context switches per second under `stress-ng --switch 4`.

**Happened:** 5,000–8,000 per second while mostly idle, and 95,000–240,000 under
the stress test, about five times the guess at peak. `bpftool prog list` showed
`on_switch` loaded (104 bytes of BPF bytecode, 74 bytes after the JIT). With
`if (count)` removed, the verifier refused the program:
`R0 invalid mem access 'map_value_or_null'`.

**What I now believe:** _(one sentence, in your own words: why did the kernel
refuse the program without `if (count)`?)_
