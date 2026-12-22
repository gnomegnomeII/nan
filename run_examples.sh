#!/bin/sh
# builds everuything then compiles + runs all the examples end to end,
# digging them out of the example subdirs. heads up: some exit codes
# are'nt zero and thats FINE - programs exit with r0 & 255 at halt,
# on purpose.
set -eu
cd "$(dirname "$0")"
make -s all
status=0

for f in examples/*/*.nan; do
    base="${f%.nan}"
    ./bin/nanac  "$f"         -o "$base.nasm" 2>/dev/null
    ./bin/nanasm "$base.nasm" -o "$base.nanb"
    echo "== $f =="
    # programs that READ (18) get sample input; others get /dev/null
    code=0
    case "$f" in
        */gcd.nan)     echo "252 105"      | ./bin/nanvm "$base.nanb" || code=$? ;;
        */sum.nan)     echo "20 22"        | ./bin/nanvm "$base.nanb" || code=$? ;;
        */factorial.nan) echo 10           | ./bin/nanvm "$base.nanb" || code=$? ;;
        */digitsum.nan)  echo 12345        | ./bin/nanvm "$base.nanb" || code=$? ;;
        */reverse.nan)   echo 12345        | ./bin/nanvm "$base.nanb" || code=$? ;;
        */power.nan)     printf '2 10\n'   | ./bin/nanvm "$base.nanb" || code=$? ;;
        */max2.nan)      printf '3 7\n'    | ./bin/nanvm "$base.nanb" || code=$? ;;
        */absval.nan)    echo -42          | ./bin/nanvm "$base.nanb" || code=$? ;;
        */avg.nan)       printf '3\n10\n20\n30\n' | ./bin/nanvm "$base.nanb" || code=$? ;;
        */cat.nan)       printf 'meow mix\n' | ./bin/nanvm --no-jit "$base.nanb" || code=$? ;;
        */upper.nan)     printf 'shout it loud\n' | ./bin/nanvm --no-jit "$base.nanb" || code=$? ;;
        *filedemo*)      echo "hello from the subdir era" | ./bin/nanvm --no-jit "$base.nanb" "$base.txt" >/dev/null || code=$?
                         ./bin/nanvm --no-jit "$base.nanb" "$base.txt" || code=$? ;;
        *)               ./bin/nanvm "$base.nanb" </dev/null || code=$? ;;
    esac
    # HALT exits with r0 & 0xFF — that is part of the language, not a failure
    echo "[exit $code]"
done
