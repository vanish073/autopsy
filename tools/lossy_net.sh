#!/bin/sh
# A private network that loses packets, for the testbed.
#
#   sudo tools/lossy_net.sh up [percent]     create it (default: lose 5%)
#   sudo tools/lossy_net.sh run COMMAND...   run a command inside it
#   sudo tools/lossy_net.sh counters         the kernel's own count of resent packets in it
#   sudo tools/lossy_net.sh down             remove it
#
# It is a network namespace: a second, separate "localhost" that only programs
# started with "run" can see. The machine's normal network is not touched, and
# nothing survives a restart.
set -eu
name=autopsy-lossy
[ "$(id -u)" -eq 0 ] || { echo "needs root: sudo $0 ..." >&2; exit 2; }
command=${1:-}
[ $# -eq 0 ] || shift

down() { if ip netns list | grep -qw "$name"; then ip netns delete "$name"; fi; }
# Only the network is switched; "ip netns exec" would replace /sys as well.
inside() { nsenter --net="/run/netns/$name" "$@"; }

case $command in
up)
    percent=${1:-5}
    case $percent in '' | *[!0-9]*) echo "percent must be a whole number" >&2; exit 2 ;; esac
    [ "$percent" -le 50 ] || { echo "at most 50 percent" >&2; exit 2; }
    if ip netns list | grep -qw "$name"; then echo "already there; run '$0 down' first" >&2; exit 1; fi
    trap 'status=$?; [ $status -eq 0 ] || down; exit $status' EXIT
    ip netns add "$name"
    inside ip link set lo up
    if [ "$percent" -gt 0 ]; then inside tc qdisc add dev lo root netem loss "$percent%"; fi
    echo "private network '$name' loses $percent% of all packets"
    ;;
run) [ $# -gt 0 ] || { echo "run what?" >&2; exit 2; }; inside "$@" ;;
counters) inside awk '$1 == "Tcp:" { if (!seen++) split($0, names); else for (i in names) if (names[i] == "RetransSegs") print "RetransSegs", $i }' /proc/net/snmp ;;
down) down; echo "private network removed" ;;
*) echo "usage: sudo $0 up [percent] | run COMMAND... | counters | down" >&2; exit 2 ;;
esac
