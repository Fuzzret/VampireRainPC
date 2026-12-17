#!/bin/sh
# Runs tunnel_test in a few arrangements on this machine (loopback): joining
# a host directly, two players through a host, everyone through the relay,
# and a wrong password. Usage: tunnel_test.sh <folder with tunnel_test and vr_relay>
set -u
bin=${1:-.}
fail=0
pids=""
bg() { "$@" & pids="$pids $!"; }
stop() { kill $pids 2>/dev/null; pids=""; sleep 0.2; }

echo "== direct join"
bg "$bin/tunnel_test" host 47001 -; sleep 0.3
"$bin/tunnel_test" probe 47002 127.0.0.1:47001 || fail=1
stop

echo "== two players through the host"
bg "$bin/tunnel_test" host 47011 -; sleep 0.3
"$bin/tunnel_test" join 47012 127.0.0.1:47011 & j=$!
sleep 0.5
"$bin/tunnel_test" shout 47013 127.0.0.1:47011 || fail=1
wait $j || fail=1
stop

echo "== everyone through the relay, with a password"
bg "$bin/vr_relay" --port 47020 --password pw; sleep 0.3
bg "$bin/tunnel_test" host 47021 127.0.0.1:47020 pw; sleep 0.5
"$bin/tunnel_test" join 47022 127.0.0.1:47020 pw & j=$!
sleep 0.5
"$bin/tunnel_test" shout 47023 127.0.0.1:47020 pw || fail=1
wait $j || fail=1
stop

echo "== a different password is ignored"
bg "$bin/tunnel_test" host 47031 - pw; sleep 0.3
if "$bin/tunnel_test" probe 47032 127.0.0.1:47031 other; then fail=1; fi
stop

[ $fail = 0 ] && echo "ALL PASSED" || echo "SOME FAILED"
exit $fail
