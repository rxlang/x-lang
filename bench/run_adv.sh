#!/bin/sh
# 高级特性专项基准（box 反射 PEG quote proxy sourcemap cordis buildgraph）
# 用法：bench/run_adv.sh [--no-jit]
set -e
BIN=${XEN:-build/native/xen}
DIR=$(dirname "$0")
ONLY_NOJIT=0
[ "$1" = "--no-jit" ] && ONLY_NOJIT=1

run_one() {
    f=$1
    best=999999
    for _ in 1 2 3; do
        s=$(date +%s%N)
        "$BIN" run "$f" >/dev/null
        e=$(date +%s%N)
        ms=$(( (e - s) / 1000000 ))
        [ "$ms" -lt "$best" ] && best=$ms
    done
    echo "$best"
}
run_one_nojit() {
    f=$1
    best=999999
    for _ in 1 2 3; do
        s=$(date +%s%N)
        "$BIN" run --no-jit "$f" >/dev/null
        e=$(date +%s%N)
        ms=$(( (e - s) / 1000000 ))
        [ "$ms" -lt "$best" ] && best=$ms
    done
    echo "$best"
}

printf '%-9s %10s %10s %8s\n' bench no-jit jit speedup
for b in box refl peg quote proxy smap cordis bgraph; do
    f="$DIR/$b.x"
    nj=$(run_one_nojit "$f")
    if [ "$ONLY_NOJIT" = "1" ]; then
        printf '%-9s %8sms\n' "$b" "$nj"
        continue
    fi
    j=$(run_one "$f")
    if [ "$j" -gt 0 ]; then
        sp=$(awk "BEGIN{printf \"%.2fx\", $nj/$j}")
    else
        sp="-"
    fi
    printf '%-9s %8sms %8sms %8s\n' "$b" "$nj" "$j" "$sp"
done
