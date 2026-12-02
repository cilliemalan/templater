#!/bin/bash
# Estimates what a machine of a few cores does, by running replicas of the
# server in containers confined to that many CPUs of this one, and load_bench
# against all of them from the CPUs that are left. Needs Docker with Compose
# and a release build of load_bench.
#
# Usage: test/bench/replicas-bench.sh [options]
#   --cores N        N physical cores, one CPU (hardware thread) each
#   --vcpus N        N CPUs as N/2 physical cores with both of their threads,
#                    as a cloud machine of N vCPUs usually is
#   --cpuset LIST    the replicas' CPUs, chosen by hand (as taskset -c takes them)
#   --client LIST    load_bench's CPUs (default: all CPUs of the other cores)
#   --replicas N     replicas (default: one per CPU)
#   --seconds S      seconds per row (default 5)
#   --size BYTES     template size (default 100000)
#   --build DIR      build directory with load_bench (default build)
#   --keep           leave the replicas running at the end
#   Arguments after -- are load_bench's connection counts (default: 1, 2, 4
#   and 16 per replica).
#
# --cores and --vcpus take the fastest cores (highest maximum frequency), and
# leave core 0, which serves more interrupts, for last.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
cores= vcpus= cpuset= client= replicas= seconds=5 size=100000 build=build keep=
counts=()
while [ $# -gt 0 ]; do
    case "$1" in
        --cores) cores=$2; shift 2 ;;
        --vcpus) vcpus=$2; shift 2 ;;
        --cpuset) cpuset=$2; shift 2 ;;
        --client) client=$2; shift 2 ;;
        --replicas) replicas=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --size) size=$2; shift 2 ;;
        --build) build=$2; shift 2 ;;
        --keep) keep=1; shift ;;
        --) shift; counts=("$@"); break ;;
        -h|--help) sed -n '2,/^set -eu/p' "$0" | sed '$d; s/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown option: $1 (see --help)" >&2; exit 2 ;;
    esac
done
given=${cores:+1}${vcpus:+1}${cpuset:+1}
[ "$given" = 1 ] ||
    { echo "give one of --cores, --vcpus and --cpuset (see --help)" >&2; exit 2; }
[ -x "$build/load_bench" ] || { echo "no $build/load_bench: build the release preset first" >&2; exit 1; }

# Lines of "core maxmhz cpu,cpu,...", fastest first and core 0 last among equals.
topology=$(lscpu -p=CORE,MAXMHZ,CPU | grep -v '^#' | awk -F, '
    { mhz[$1] = ($2 == "" ? 0 : $2) + 0; cpus[$1] = ($1 in cpus) ? cpus[$1] "," $3 : $3 }
    END { for (c in cpus) printf "%d %d %d %s\n", (c == 0), -mhz[c], c, cpus[c] }' |
    sort -k2,2n -k1,1n -k3,3n | awk '{ print $3, -$2, $4 }')

if [ -n "$cores" ] || [ -n "$vcpus" ]; then
    if [ -n "$cores" ]; then
        chosen=$(head -n "$cores" <<<"$topology")
        [ "$(wc -l <<<"$chosen")" -eq "$cores" ] || { echo "this machine has fewer than $cores cores" >&2; exit 1; }
        cpuset=$(awk '{ split($3, c, ","); printf "%s%s", (NR > 1 ? "," : ""), c[1] }' <<<"$chosen")
    else
        [ $((vcpus % 2)) -eq 0 ] || { echo "--vcpus must be even" >&2; exit 1; }
        chosen=$(awk -F'[ ,]' 'NF == 4' <<<"$topology" | head -n $((vcpus / 2)))
        [ "$(wc -l <<<"$chosen")" -eq $((vcpus / 2)) ] ||
            { echo "this machine has fewer than $((vcpus / 2)) cores with two threads" >&2; exit 1; }
        cpuset=$(awk '{ printf "%s%s", (NR > 1 ? "," : ""), $3 }' <<<"$chosen")
    fi
    # A few hundred MHz between turbo bins of one kind of core is no matter;
    # performance and efficiency cores together are.
    if awk '{ if (min == "" || $2 < min) min = $2; if ($2 > max) max = $2 }
            END { exit !(min < 0.85 * max) }' <<<"$chosen"; then
        echo "warning: the chosen cores are of different speeds (maximum MHz: $(awk '{ print $2 }' <<<"$chosen" | sort -u | tr '\n' ' '))" >&2
    fi
fi

# The CPUs of the replicas, one per line, and by default the client gets every
# CPU of every core that has none of them.
expand() { tr ',' '\n' <<<"$1" | awk -F- '{ for (i = $1; i <= ($2 == "" ? $1 : $2); i++) print i }'; }
server_cpus=$(expand "$cpuset")
if [ -z "$client" ]; then
    client=$(awk -v used="$(tr '\n' ',' <<<"$server_cpus")" '
        BEGIN { split(used, u, ","); for (i in u) if (u[i] != "") taken[u[i]] = 1 }
        { n = split($3, c, ","); busy = 0; for (i = 1; i <= n; i++) if (c[i] in taken) busy = 1
          if (!busy) for (i = 1; i <= n; i++) out = out (out == "" ? "" : ",") c[i] }
        END { print out }' <<<"$topology")
    [ -n "$client" ] || { echo "no CPUs are left for the client: give --client" >&2; exit 1; }
fi
cpu_count=$(wc -l <<<"$server_cpus")
replicas=${replicas:-$cpu_count}
client_count=$(expand "$client" | wc -l)
if [ ${#counts[@]} -eq 0 ]; then
    counts=("$replicas" $((2 * replicas)) $((4 * replicas)) $((16 * replicas)))
fi

compose=(docker compose -f "$here/compose.yaml")
export TEMPLATER_BENCH_CPUSET=$cpuset
timing=$(mktemp)
frequencies=$(mktemp)
sampler=
cleanup() {
    [ -z "$sampler" ] || kill "$sampler" 2>/dev/null || true
    rm -f "$timing" "$frequencies"
    if [ -z "$keep" ]; then "${compose[@]}" down --timeout 2 >/dev/null 2>&1 || true; fi
}
trap cleanup EXIT

echo "Replicas: $replicas on CPUs $cpuset ($cpu_count CPUs). Client: CPUs $client."
governor=$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null || true)
profile=$(cat /sys/firmware/acpi/platform_profile 2>/dev/null || true)
[ -n "$governor$profile" ] && echo "CPU frequency governor: ${governor:-?}, platform profile: ${profile:-?}."
"${compose[@]}" build --quiet
"${compose[@]}" up --detach --quiet-pull --force-recreate --scale templater="$replicas" 2>&1 | grep -v -E '^\s*$' >&2 || true

targets=
for id in $("${compose[@]}" ps --quiet templater); do
    ip=$(docker inspect --format '{{range .NetworkSettings.Networks}}{{.IPAddress}}{{end}}' "$id")
    for _ in $(seq 100); do
        if timeout 0.2 bash -c "exec 3<>/dev/tcp/$ip/3000" 2>/dev/null; then break; fi
        sleep 0.05
    done
    timeout 0.2 bash -c "exec 3<>/dev/tcp/$ip/3000" 2>/dev/null ||
        { echo "replica $ip did not start" >&2; docker logs "$id" >&2; exit 1; }
    targets=${targets:+$targets,}$ip:3000
done
[ "$(tr ',' '\n' <<<"$targets" | wc -l)" -eq "$replicas" ] || { echo "not every replica started" >&2; exit 1; }
echo

# The replicas' CPUs' frequency, averaged over them, every half second: a
# laptop, or a machine short of cooling, slows its cores under load, and its
# results then say little about a server.
frequency_files=()
for cpu in $server_cpus; do
    file=/sys/devices/system/cpu/cpu$cpu/cpufreq/scaling_cur_freq
    [ -r "$file" ] && frequency_files+=("$file")
done
if [ ${#frequency_files[@]} -gt 0 ]; then
    while :; do
        awk '{ sum += $1 } END { printf "%.0f\n", sum / NR / 1000 }' "${frequency_files[@]}"
        sleep 0.5
    done >"$frequencies" &
    sampler=$!
fi

TIMEFORMAT='%R %U %S'
{ time taskset -c "$client" "$build/load_bench" "$targets" "$seconds" "$size" "${counts[@]}" 2>&1; } 2>"$timing" ||
    { cat "$timing" >&2; exit 1; }
read -r real user sys <"$timing"
awk -v r="$real" -v u="$user" -v s="$sys" -v n="$client_count" 'BEGIN {
    printf "\nThe client used %.2f of its %d CPUs on average", (u + s) / r, n
    if ((u + s) / (r * n) > 0.6) printf ": it may be what limits the results, so give it more CPUs"
    print "."
}'
if [ -n "$sampler" ]; then
    kill "$sampler" 2>/dev/null || true
    wait "$sampler" 2>/dev/null || true
    sampler=
    rated=$(for cpu in $server_cpus; do cat "/sys/devices/system/cpu/cpu$cpu/cpufreq/cpuinfo_max_freq"; done 2>/dev/null |
        awk '{ sum += $1 } END { if (NR) printf "%.0f", sum / NR / 1000 }')
    sort -n "$frequencies" | awk -v rated="$rated" '
        { f[NR] = $1; sum += $1 }
        END {
            if (!NR) exit
            printf "The replicas'"'"' CPUs ran at %.0f MHz on average (from %d to %d)", sum / NR, f[1], f[NR]
            if (rated) printf ", of at most %d MHz", rated
            print "."
            if (rated && sum / NR < 0.7 * rated) {
                print "warning: the CPUs were held well below their speed, by power or heat limits or the frequency"
                print "governor, so these results understate a machine whose cores keep their speed under load."
            }
        }'
fi
