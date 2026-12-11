#!/usr/bin/env bash
# Benchmarks HEAD against a baseline on this machine.
#
#   bench/run.sh <out_dir>
#
# Baseline: $BENCH_BASE if set, else the latest v* tag before HEAD, else
# $BENCH_FALLBACK_BASE, else HEAD^.
# Writes <out_dir>/report (archived) and <out_dir>/work (builds, scratch).
# Exits non-zero if the candidate fails to build or any candidate run fails.
set -euo pipefail

out="${1:?usage: bench/run.sh <out_dir>}"
root="$(git rev-parse --show-toplevel)"
cd "$root"
# shellcheck source=bench/bench.env
source bench/bench.env

missing=()
for t in git cmake ninja clang++ mold pkg-config python3 size taskset findmnt lsblk /usr/bin/time; do
  command -v "$t" >/dev/null || missing+=("$t")
done
if ((${#missing[@]})); then
  echo "::error::missing on the runner: ${missing[*]} (see docs/benchmarking.md)"
  exit 1
fi
command -v perf >/dev/null || echo "::warning::perf not installed: CPU counters will be n/a"

report="$out/report"
work="$out/work"
cache="${XDG_CACHE_HOME:-$HOME/.cache}/linerate-bench"
rm -rf "$out"
mkdir -p "$report/raw/base" "$report/raw/cand" "$work" "$cache" "$DATA_DIR"

section() { printf '\n### %s\n' "$1"; }
or_na() { "$@" 2>/dev/null || echo "n/a"; }

# ---- revisions -------------------------------------------------------------
cand_sha="$(git rev-parse HEAD)"
base_ref="${BENCH_BASE:-}"
[[ -z "$base_ref" ]] && base_ref="$(git describe --tags --abbrev=0 --match 'v*' HEAD^ 2>/dev/null || true)"
[[ -z "$base_ref" ]] && base_ref="${BENCH_FALLBACK_BASE:-HEAD^}"
base_sha="$(git rev-parse --verify "${base_ref}^{commit}")"
git worktree prune
git worktree add --detach "$work/base-src" "$base_sha" >/dev/null

# ---- CPU -------------------------------------------------------------------
expand_cpus() { # "1-3,6" -> "1 2 3 6"
  local part
  IFS=, read -ra parts <<<"$1"
  for part in "${parts[@]}"; do
    [[ "$part" == *-* ]] && seq "${part%-*}" "${part#*-}" || echo "$part"
  done
}
cpu="$BENCH_CPU"
if [[ "$cpu" == auto ]]; then
  cpu=""
  for c in $(expand_cpus "$(cat /sys/devices/system/cpu/isolated 2>/dev/null)"); do
    if [[ "$c" != "$SQPOLL_CPU" ]]; then cpu="$c"; break; fi
  done
fi
pin=()
[[ -n "$cpu" ]] && pin=(taskset -c "$cpu")

# ---- dataset ---------------------------------------------------------------
gen_hash="$(sha256sum bench/gen_pcapng.py | cut -c1-12)"
dataset="$DATA_DIR/linerate-${DATASET_SIZE_MB}MB-seed${DATASET_SEED}-${gen_hash}.pcapng"
if [[ ! -f "$dataset" ]]; then
  echo "Generating dataset $dataset"
  find "$DATA_DIR" -maxdepth 1 -name 'linerate-*.pcapng' -delete
  python3 bench/gen_pcapng.py "$dataset.tmp" "$DATASET_SIZE_MB" "$DATASET_SEED"
  mv "$dataset.tmp" "$dataset"
fi

# ---- environment (printed to the log, kept in the report) ------------------
data_dev="$(or_na findmnt -no SOURCE -T "$dataset")"
data_disk="$(or_na lsblk -no PKNAME "$data_dev" | head -1)"
{
  echo "candidate: $cand_sha  $(git log -1 --format=%s HEAD)"
  echo "baseline:  $base_ref -> $base_sha  $(git log -1 --format=%s "$base_sha")"
  section "config (bench/bench.env, resolved)"
  echo "ITERATIONS=$ITERATIONS WARMUP=$WARMUP"
  echo "DATASET=$dataset ($(stat -c %s "$dataset") bytes, seed $DATASET_SEED)"
  echo "BENCH_CPU=${cpu:-unpinned} SQPOLL_CPU=$SQPOLL_CPU"
  echo "PERF_EVENTS=$PERF_EVENTS"
  section kernel
  uname -r
  cat /proc/cmdline
  section cpu
  lscpu
  echo "microcode: $(or_na grep -m1 -oP 'microcode\s*:\s*\K\S+' /proc/cpuinfo)"
  echo "isolated: $(or_na cat /sys/devices/system/cpu/isolated)"
  echo "smt: $(or_na cat /sys/devices/system/cpu/smt/control)"
  if [[ -n "$cpu" ]]; then
    echo "governor(cpu$cpu): $(or_na cat "/sys/devices/system/cpu/cpu$cpu/cpufreq/scaling_governor")"
  fi
  echo "no_turbo: $(or_na cat /sys/devices/system/cpu/intel_pstate/no_turbo)"
  echo "boost: $(or_na cat /sys/devices/system/cpu/cpufreq/boost)"
  section memory
  grep -i huge /proc/meminfo
  echo "1G hugepages: $(or_na cat /sys/kernel/mm/hugepages/hugepages-1048576kB/nr_hugepages)"
  section storage
  echo "dataset fs: $(stat -f -c %T "$dataset")  device: $data_dev  disk: $data_disk"
  echo "disk model: $(or_na lsblk -dno MODEL "/dev/$data_disk")"
  echo "max_sectors_kb: $(or_na cat "/sys/block/$data_disk/queue/max_sectors_kb")"
  section toolchain
  or_na clang++ --version | head -1
  or_na cmake --version | head -1
  echo "ninja $(or_na ninja --version)"
  or_na mold --version
  echo "liburing $(or_na pkg-config --modversion liburing)"
  or_na perf --version
  echo "perf_event_paranoid=$(or_na cat /proc/sys/kernel/perf_event_paranoid)"
} 2>&1 | tee "$report/env.txt"

# ---- build -----------------------------------------------------------------
build() { # name src_dir
  local name="$1" src="$2" bdir="$work/build-$1" log="$report/build-$1.log"
  local status=ok t0 t1 secs=null warnings=null bin_bytes=null text_bytes=null
  echo "Building $name ($src)"
  if cmake -S "$src" -B "$bdir" -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DFETCHCONTENT_BASE_DIR="$cache/fetchcontent" >"$log" 2>&1; then
    t0="$(date +%s.%N)"
    if cmake --build "$bdir" --target binary >>"$log" 2>&1; then
      t1="$(date +%s.%N)"
      secs="$(awk -v a="$t0" -v b="$t1" 'BEGIN{printf "%.2f", b-a}')"
      bin_bytes="$(stat -c %s "$bdir/binary")"
      text_bytes="$(size -A "$bdir/binary" | awk '$1==".text"{print $2}')"
    else
      status=build_failed
    fi
    warnings="$(grep -c 'warning:' "$log" || true)"
  else
    status=configure_failed
  fi
  printf '{"status":"%s","build_s":%s,"warnings":%s,"binary_bytes":%s,"text_bytes":%s}\n' \
    "$status" "$secs" "$warnings" "$bin_bytes" "$text_bytes" | tee "$report/build-$name.json"
  [[ "$status" == ok ]]
}
base_ok=1
cand_ok=1
build base "$work/base-src" || base_ok=0
build cand "$root" || cand_ok=0
if ((!cand_ok)); then
  echo "::error::candidate build failed, see build-cand.log"
  tail -50 "$report/build-cand.log"
fi

# ---- run -------------------------------------------------------------------
have_perf=0
command -v perf >/dev/null && have_perf=1
ctl="$work/perf.ctl"
ack="$work/perf.ack"
cand_failures=0

run_one() { # name label
  local name="$1" label="$2" d="$report/raw/$1" rc=0
  local bin="$work/build-$name/binary"
  local cmd=("${pin[@]}" /usr/bin/time -f 'maxrss_kb=%M' -o "$d/$label.time" "$bin" "$dataset")
  if ((have_perf)); then
    rm -f "$ctl" "$ack"
    mkfifo "$ctl" "$ack"
    perf stat -x, -o "$d/$label.perf.csv" -e "$PERF_EVENTS" -D -1 \
      --control "fifo:$ctl,$ack" -- \
      env LINERATE_PERF_CTL="$ctl" LINERATE_PERF_ACK="$ack" "${cmd[@]}" \
      >"$d/$label.stdout" 2>"$d/$label.stderr" || rc=$?
  else
    "${cmd[@]}" >"$d/$label.stdout" 2>"$d/$label.stderr" || rc=$?
  fi
  echo "$rc" >"$d/$label.rc"
  printf '%-4s %-10s rc=%s %s %s\n' "$name" "$label" "$rc" \
    "$(grep -h linerate_stats "$d/$label.stderr" || echo 'no stats')" \
    "$(grep -h maxrss_kb "$d/$label.time" || true)"
  if ((rc != 0)) && [[ "$name" == cand ]]; then cand_failures=$((cand_failures + 1)); fi
}

for ((i = 0; i < WARMUP + ITERATIONS; i++)); do
  if ((i < WARMUP)); then label="warmup-$i"; else label="run-$((i - WARMUP))"; fi
  # Interleaved so slow drift (thermals, background) hits both equally.
  ((base_ok)) && run_one base "$label"
  ((cand_ok)) && run_one cand "$label"
done

# ---- report ----------------------------------------------------------------
{
  echo "base_ref=$base_ref"
  echo "base_sha=$base_sha"
  echo "cand_sha=$cand_sha"
} >"$report/revisions.txt"
python3 bench/compare.py "$report" | tee "$report/summary.md"
if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then
  cat "$report/summary.md" >>"$GITHUB_STEP_SUMMARY"
fi
git worktree remove --force "$work/base-src" || true

((cand_ok)) || exit 1
if ((cand_failures)); then
  echo "::error::$cand_failures candidate run(s) exited non-zero, see raw/cand/*.stderr"
  exit 1
fi
