#!/usr/bin/env bash
# SRT passphrase, end to end: moq2ts-cli listens with a passphrase file, and
# srt-live-transmit calls it with the right passphrase (the media flows), a
# wrong one, and none (both rejected: moq2ts logs the caller's address and
# socket id, and libsrt's rejection names the same socket id). A key file that
# others can read stops moq2ts at start.
#
#   tests/srt-passphrase-e2e.sh [path/to/moq2ts-cli]
#
# Needs srt-live-transmit (package srt-tools; SRT_LIVE_TRANSMIT overrides the
# path) and ffmpeg; skipped (exit 0) without them. Not part of ctest. The
# passphrases are made for the run; srt-live-transmit takes its passphrase in
# its URI, so the test key shows in that process's arguments. LOOP sets the
# loopback address (default ::1). ENDPOINT (default mock://local) and
# ENDPOINT_FLAGS name the relay. KEEP=1 keeps the logs. Exit 0 = pass.
set -u
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CLI="${1:-$SCRIPT_DIR/../build/moq2ts-cli}"
SLT="${SRT_LIVE_TRANSMIT:-$(command -v srt-live-transmit || true)}"
LOOP="${LOOP:-::1}"
PORT="${PORT:-19875}"
SECONDS_RIGHT="${SECONDS_RIGHT:-20}"
if [ -z "$SLT" ] || [ ! -x "$SLT" ] || ! command -v ffmpeg > /dev/null; then
  echo "skipped: needs srt-live-transmit and ffmpeg"
  exit 0
fi
URL_HOST="$LOOP"; [[ $LOOP == *:* ]] && URL_HOST="[$LOOP]"
WORK="$(mktemp -d)"
pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2> /dev/null; done; wait 2> /dev/null; [ -n "${KEEP:-}" ] && echo "logs kept in $WORK" || rm -rf "$WORK"; }
trap cleanup EXIT
fail=0
check() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; fail=1; fi; }

KEY="$(head -c 18 /dev/urandom | od -An -tx1 | tr -d ' \n')"   # 36 hex characters
WRONG="$(head -c 18 /dev/urandom | od -An -tx1 | tr -d ' \n')"
( umask 077; printf '%s\n' "$KEY" > "$WORK/srt-pass" )
chmod 0400 "$WORK/srt-pass"
cat > "$WORK/srt.json" <<EOF
{ "srt_callers": [{ "id": "enc", "srt": { "mode": "listener", "host": "$LOOP", "port": $PORT,
  "latency_ms": 400, "passphrase_file": "$WORK/srt-pass", "pbkeylen": 16 } }] }
EOF

# A synthetic 25 Mb/s SPTS (H.264 test pattern), paced in real time.
feed() {  # feed <seconds> <srt query>
  timeout "$1" ffmpeg -nostdin -loglevel error -re -f lavfi -i testsrc2=size=1280x720:rate=25 \
    -c:v libx264 -preset ultrafast -tune zerolatency -g 25 -b:v 20M -maxrate 20M -bufsize 2M \
    -f mpegts -muxrate 25000k pipe:1 2> /dev/null |
    timeout "$1" "$SLT" -q file://con "srt://$URL_HOST:$PORT?mode=caller&latency=400$2" > "$WORK/slt.log" 2>&1
}

"$CLI" --endpoint "${ENDPOINT:-mock://local}" ${ENDPOINT_FLAGS:-} --namespace enc/test --srt-config "$WORK/srt.json" \
  > "$WORK/out.log" 2> "$WORK/err.log" &
CLI_PID=$!; pids+=("$CLI_PID")
sleep 2
check "moq2ts listens with the passphrase" "grep -q 'Encrypted: passphrase from passphrase_file, pbkeylen=16' '$WORK/err.log'"

# Right passphrase: the media flows.
feed "$SECONDS_RIGHT" "&passphrase=$KEY&pbkeylen=16"
sleep 2
check "right passphrase: the caller connects" "grep -q 'Caller connected' '$WORK/err.log'"
# What SRT delivered, decrypted ([srt] link line): about 2400 packets/s at
# 25 Mb/s. (The mock publisher paces its Objects far below 25 Mb/s, so ring
# drops behind it say nothing about SRT; give ENDPOINT a relay to see the
# whole path.)
recv="$(grep -o '^\[srt\] rtt_ms=.* recv=[0-9]*' "$WORK/out.log" | grep -o 'recv=[0-9]*' | cut -d= -f2 | sort -n | tail -1)"
check "right passphrase: SRT received ${recv:-0} packets" "[ '${recv:-0}' -gt $((SECONDS_RIGHT * 1000)) ]"
objects="$(grep -o '^\[stats\] objects=[0-9]*' "$WORK/out.log" | cut -d= -f2 | sort -n | tail -1)"
check "right passphrase: the publisher got ${objects:-0} Objects" "[ '${objects:-0}' -gt 0 ]"
echo "     SRT ring drops: $(grep -c 'ring dropped' "$WORK/err.log")"
warnings_right="$(grep -c '!W:' "$WORK/err.log")"
echo "     libsrt warnings during the ${SECONDS_RIGHT} s session and its end: $warnings_right"

# Wrong passphrase, then none: rejected; the two lines pair by socket id.
for case in "wrong:&passphrase=$WRONG&pbkeylen=16:BADSECRET" "none::UNSECURE"; do
  name="${case%%:*}"; rest="${case#*:}"; query="${rest%:*}"; reason="${rest##*:}"
  before="$(grep -c '\[SRT\] caller ' "$WORK/err.log")"
  feed 4 "$query"
  sleep 1
  line="$(grep '\[SRT\] caller ' "$WORK/err.log" | sed -n "$((before + 1))p")"
  id="$(sed -n 's/.*(@\([0-9]*\)).*/\1/p' <<< "$line")"
  check "$name passphrase: moq2ts logs the caller ($line)" "[ -n '$id' ]"
  check "$name passphrase: libsrt's rejection names @$id and $reason" \
    "grep -q '@$id:newConnection: connection rejected due to: .*$reason' '$WORK/err.log'"
  grep "@$id:newConnection" "$WORK/err.log" | head -1 | sed 's/^/     /'
done
check "moq2ts is still running" "kill -0 $CLI_PID"
check "no log line names the passphrase" "! grep -qF '$KEY' '$WORK/err.log' '$WORK/out.log'"
kill "$CLI_PID" 2> /dev/null; wait "$CLI_PID" 2> /dev/null

# A key file that others can read: moq2ts stops at start.
chmod 0644 "$WORK/srt-pass"
"$CLI" --endpoint mock://local --namespace enc/test --srt-config "$WORK/srt.json" > /dev/null 2> "$WORK/err644.log"
rc=$?
check "a 0644 key file stops moq2ts (exit $rc)" "[ $rc -ne 0 ] && grep -q 'must not be accessible to its group or others' '$WORK/err644.log'"

[ $fail = 0 ] && echo "PASS" || echo "FAIL"
exit $fail
