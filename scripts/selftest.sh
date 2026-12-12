#!/usr/bin/env bash
# ============================================================================
# 自测脚本：构建 -> CLI 检查点 -> HTTP 服务检查点 -> 异常输入 -> 内存报告
# 用法: scripts/selftest.sh [输出目录]
#   输出目录缺省取 $SOLO_CHECK_OUTPUT_DIR，未设置时用 mktemp -d /tmp/solo-check.XXXXXXXX
# ============================================================================
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="${1:-${SOLO_CHECK_OUTPUT_DIR:-$(mktemp -d /tmp/solo-check.XXXXXXXX)}}"
mkdir -p "$OUT"
LOG="$OUT/selftest.log"
: > "$LOG"

PORT="${EXPOSURE_TEST_PORT:-18080}"
CLI="$ROOT/build/exposure-cli"
SRV="$ROOT/build/exposure-server"

echo "[selftest] output dir: $OUT" | tee -a "$LOG"

# ---- 1. 构建 ---------------------------------------------------------------
echo "[selftest] building..." | tee -a "$LOG"
make -C "$ROOT" -j"$(nproc)" >> "$LOG" 2>&1

# ---- 2. CLI 检查点 ---------------------------------------------------------
echo "[selftest] CLI checkpoint cases..." | tee -a "$LOG"
"$CLI" 200 12 > "$OUT/cli_200_12.json"
"$CLI" 201 12 > "$OUT/cli_201_12.json"
"$CLI" 200 14 > "$OUT/cli_200_14.json"
"$CLI" 200 11 > "$OUT/cli_200_11.json"
cat "$OUT/cli_200_12.json" "$OUT/cli_201_12.json" >> "$LOG"

# ---- 3. 启动服务 -----------------------------------------------------------
echo "[selftest] starting server on :$PORT ..." | tee -a "$LOG"
EXPOSURE_PORT=$PORT "$SRV" > "$OUT/server.log" 2>&1 &
SRV_PID=$!
trap 'kill $SRV_PID 2>/dev/null || true' EXIT
for i in $(seq 1 50); do
  if curl -fsS "http://127.0.0.1:$PORT/health" > /dev/null 2>&1; then break; fi
  sleep 0.2
done
curl -fsS "http://127.0.0.1:$PORT/health" | tee -a "$LOG"

post() { # post <precool> <sat> <outfile>
  curl -fsS -X POST "http://127.0.0.1:$PORT/exposure" \
    -H 'Content-Type: application/json' \
    -d "{\"precool_ms\":$1,\"saturation_g_m3\":$2}" -o "$3"
}

echo "[selftest] POST /exposure checkpoint cases..." | tee -a "$LOG"
post 200 12 "$OUT/http_200_12.json"
post 201 12 "$OUT/http_201_12.json"
cat "$OUT/http_200_12.json" "$OUT/http_201_12.json" >> "$LOG"

# ---- 4. 断言 ---------------------------------------------------------------
echo "[selftest] asserting..." | tee -a "$LOG"
python3 - "$OUT" << 'PYEOF' | tee -a "$LOG"
import json, sys, math
out = sys.argv[1]
fails = []

def load(name):
    with open(f"{out}/{name}") as f:
        return json.load(f)

def check(cond, msg):
    print(("PASS  " if cond else "FAIL  ") + msg)
    if not cond:
        fails.append(msg)

# 题目给定检查点 1: T1=200 ms, S=12 -> 无水 89~126 ms, 拍不满
r = load("http_200_12.json")
f = r["intervals"]["fine"]
c = r["intervals"]["coarse"]
check(abs(f["dry_start_ms"] - 89.0) <= 0.5,  f"fine dry_start {f['dry_start_ms']} ~= 89 ms (+-0.5)")
check(abs(f["dry_end_ms"] - 126.0) <= 0.5,   f"fine dry_end {f['dry_end_ms']} ~= 126 ms (+-0.5)")
check(r["can_shoot"] is False,               "T1=200: 40 ms 连拍拍不满 (can_shoot=false)")
check(r["earliest_shoot_ms"] is None,        "T1=200: earliest_shoot_ms is null")
check(abs(c["dry_start_ms"] - f["dry_start_ms"]) < 8.0, "coarse dry_start 与 fine 偏差 < 8 ms")

# 题目给定检查点 2: T1=201 ms, S=12 -> 可从 86.7 ms 开拍
r = load("http_201_12.json")
f = r["intervals"]["fine"]
check(abs(f["dry_start_ms"] - 86.7) <= 0.5,  f"fine dry_start {f['dry_start_ms']} ~= 86.7 ms (+-0.5)")
check(r["can_shoot"] is True,                "T1=201: can_shoot=true")
check(abs(r["earliest_shoot_ms"] - 86.7) <= 0.5, f"earliest_shoot {r['earliest_shoot_ms']} ~= 86.7 ms")
check(f["dry_end_ms"] >= 86.7 + 40.0,        f"dry_end {f['dry_end_ms']} >= 126.7 ms (可容纳40 ms连拍)")

# CLI 与 HTTP 结果一致
r_cli = load("cli_200_12.json"); r_http = load("http_200_12.json")
check(r_cli["intervals"]["fine"]["dry_start_ms"] == r_http["intervals"]["fine"]["dry_start_ms"],
      "CLI 与 HTTP 细算结果一致")

# 边界行为: S=14/T1=200 干后 2 s 内不再结露; S=11/T1=200 水膜蒸不干
r = load("cli_200_14.json")
check(r["intervals"]["fine"]["extends_beyond_window"] is True, "S=14,T1=200: 无水时段延伸至2 s窗外")
check(r["can_shoot"] is True, "S=14,T1=200: can_shoot=true")
r = load("cli_200_11.json")
check(r["intervals"]["fine"]["dried"] is False, "S=11,T1=200: 2 s 内水膜未蒸干")
check(r["can_shoot"] is False, "S=11,T1=200: can_shoot=false")

if fails:
    print(f"\n{len(fails)} assertion(s) FAILED")
    sys.exit(1)
print("\nall assertions passed")
PYEOF

# ---- 5. 异常输入 -----------------------------------------------------------
echo "[selftest] error handling..." | tee -a "$LOG"
code=$(curl -s -o /dev/null -w '%{http_code}' -X POST "http://127.0.0.1:$PORT/exposure" -d '{"precool_ms":100,"saturation_g_m3":12}')
echo "precool=100 -> HTTP $code" | tee -a "$LOG"; [ "$code" = 400 ]
code=$(curl -s -o /dev/null -w '%{http_code}' -X POST "http://127.0.0.1:$PORT/exposure" -d '{"precool_ms":200,"saturation_g_m3":15}')
echo "sat=15 -> HTTP $code" | tee -a "$LOG"; [ "$code" = 400 ]
code=$(curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$PORT/exposure")
echo "GET /exposure -> HTTP $code" | tee -a "$LOG"; [ "$code" = 405 ]
code=$(curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$PORT/nope")
echo "GET /nope -> HTTP $code" | tee -a "$LOG"; [ "$code" = 404 ]

# ---- 6. 内存报告 -----------------------------------------------------------
echo "[selftest] solver memory report..." | tee -a "$LOG"
grep 'solver memory budget' "$OUT/server.log" | tail -1 | tee -a "$LOG" || true
g++ -O2 -std=c++17 -I"$ROOT/include" "$ROOT/scripts/memcheck.cpp" "$ROOT/build/libexposure.a" -o "$OUT/memcheck"
"$OUT/memcheck" | tee -a "$LOG"

kill $SRV_PID 2>/dev/null || true
trap - EXIT
echo "[selftest] ALL OK. artifacts in $OUT" | tee -a "$LOG"
