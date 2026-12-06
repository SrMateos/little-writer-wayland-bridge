#!/usr/bin/env bash
set -euo pipefail

SOCK="/tmp/lw-keytickd-test-$$.sock"
SOCK_ACT="/tmp/lw-keytickd-sd-$$.sock"
LOG="/tmp/lw-keytickd-test-$$.log"
LOG_ACT="/tmp/lw-keytickd-sd-$$.log"

cleanup() {
    if [ -n "${DAEMON_PID:-}" ]; then
        kill "$DAEMON_PID" 2>/dev/null || true
        wait "$DAEMON_PID" 2>/dev/null || true
    fi
    rm -f "$SOCK" "$SOCK_ACT" "$LOG" "$LOG_ACT"
}
trap cleanup EXIT

# 1. Test standalone socket mode
./lw-keytickd "$SOCK" >"$LOG" 2>&1 &
DAEMON_PID=$!

for _ in $(seq 1 20); do
    [ -S "$SOCK" ] && break
    sleep 0.1
done

if [ ! -S "$SOCK" ]; then
    echo "FAIL: lw-keytickd did not create socket $SOCK"
    cat "$LOG"
    exit 1
fi

python3 - "$SOCK" <<'EOF'
import socket, sys, time
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect(sys.argv[1])
time.sleep(0.15)
s.close()
EOF

sleep 0.2
kill -TERM "$DAEMON_PID"
wait "$DAEMON_PID"
DAEMON_PID=""

grep -q "Client connected" "$LOG"
grep -q "Client disconnected" "$LOG"

# 2. Test systemd socket activation mode (LISTEN_FDS=1 on fd 3)
python3 - "$SOCK_ACT" "$LOG_ACT" <<'EOF'
import os, signal, socket, subprocess, sys, time

sock_path, log_path = sys.argv[1], sys.argv[2]
srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
srv.bind(sock_path)
srv.listen(4)
os.set_inheritable(srv.fileno(), True)

def preexec():
    if srv.fileno() != 3:
        os.dup2(srv.fileno(), 3)
    os.set_inheritable(3, True)
    os.environ["LISTEN_FDS"] = "1"
    os.environ["LISTEN_PID"] = str(os.getpid())

with open(log_path, "wb") as logf:
    proc = subprocess.Popen(
        ["./lw-keytickd"],
        stdout=logf,
        stderr=logf,
        close_fds=False,
        preexec_fn=preexec,
    )

time.sleep(0.2)
c = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
c.connect(sock_path)
time.sleep(0.15)
c.close()
time.sleep(0.2)
proc.send_signal(signal.SIGTERM)
proc.wait(timeout=5)
srv.close()
assert os.path.exists(sock_path), "socket-activated daemon must not unlink socket"
EOF

grep -q "systemd socket activation" "$LOG_ACT"
grep -q "Client connected" "$LOG_ACT"
grep -q "Client disconnected" "$LOG_ACT"

echo "[PASS] lw-keytickd standalone + systemd socket activation OK."
