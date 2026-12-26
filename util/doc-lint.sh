#!/usr/bin/env bash
# doc-lint.sh - Strict Doxygen check of the kernel sources (src/sys).
#
# User programs (src/usr) are not checked; `make docs` still documents them.
#
# Usage: util/doc-lint.sh [--update]
#
# 1. Every .c/.h file Doxygen reads must have a /** @file ... */ comment
#    naming that file (or no name): without one Doxygen skips the whole file,
#    so none of the checks below would see it.
# 2. Doxygen runs with the repo's Doxyfile, but with EXTRACT_ALL=NO and
#    WARN_NO_PARAMDOC=YES, so it reports every undocumented function, struct,
#    macro and parameter, plus broken doc comments (unknown @param names, bad
#    commands). The normal `make docs` build hides most of these because
#    EXTRACT_ALL=YES documents everything automatically.
#
# The code already has many warnings, so .github/doxygen-baseline.txt lists
# how many each file may still have ("src/sys/ktfs.c 28"). A file that is not
# listed, including every new file, may have none. The check fails when a file
# has more warnings than its number. After documenting code, run with --update
# to lower the numbers so the fixed warnings stay fixed.
#
# Warnings depend on the Doxygen version; CI pins it in
# .github/workflows/ci.yml. Use the same version locally.

set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
baseline_file="$root/.github/doxygen-baseline.txt"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
fail=0

# 1. @file comments (same inputs and exclusions as the Doxyfile, minus src/usr)
missing=$(cd "$root" && git ls-files 'src/sys/*.[ch]' \
    | grep -v -e '/main_tests\.c$' -e '/main_ktfs_test\.c$' \
    | while read -r f; do
        # "@file" alone, or followed by this file's name; a different name
        # (say "@file elf.c" in elf.h) documents the other file instead
        name=$(grep -m1 -oE '[@\\]file([[:space:]]+[^[:space:]*]+)?' "$f" | awk '{print $2}' || true)
        if ! grep -qE '[@\\]file' "$f"; then
            echo "$f: no /** @file */ comment"
        elif [ -n "$name" ] && [ "$name" != "$(basename "$f")" ] && [ "$name" != "$f" ]; then
            echo "$f: says @file $name"
        fi
    done)
if [ -n "$missing" ]; then
    echo "Files Doxygen skips (each needs /** @file <its own name> */):"
    echo "$missing" | sed 's/^/  /'
    if [ -n "${GITHUB_ACTIONS:-}" ]; then
        echo "$missing" | sed -E 's/^([^:]+): (.*)$/::error file=\1,line=1::\2/'
    fi
    fail=1
fi

# 2. Strict Doxygen run
{
    cat "$root/Doxyfile"
    echo "OUTPUT_DIRECTORY = $out"
    echo "WARN_LOGFILE     = $out/warnings.log"
    echo "GENERATE_HTML    = NO"
    echo "HAVE_DOT         = NO"
    echo "EXTRACT_ALL      = NO"
    echo "WARN_NO_PARAMDOC = YES"
    echo "QUIET            = YES"
    echo "EXCLUDE         += src/usr"
} > "$out/Doxyfile"

# Doxygen 1.18 on macOS sometimes dies with a bus error; retry when it is
# killed by a signal (exit status above 128), give up on any other failure
for try in 1 2 3; do
    status=0
    (cd "$root" && doxygen "$out/Doxyfile" >/dev/null 2>"$out/stderr.log") || status=$?
    [ "$status" -le 128 ] && break
    echo "doxygen crashed (status $status), retrying" >&2
done
if [ "$status" -ne 0 ]; then
    cat "$out/stderr.log" >&2; exit 1
fi
# Doxygen warns about the disabled HTML output on stderr; show anything else
grep -v "No output formats selected" "$out/stderr.log" >&2 || true

# Keep "src/x.c:12: warning: msg" lines. Doxygen also prints
# "<func>: parameters of member func are not documented" with no file; each of
# those repeats a "Member func ... is not documented" warning, so drop them.
sed "s|$root/||" "$out/warnings.log" | grep -E '^src/[^:]+:[0-9]+: warning: ' \
    | sed 's/: warning: /: /' > "$out/warnings.txt" || true
total=$(wc -l < "$out/warnings.txt" | tr -d ' ')

# Warnings per file, as "src/x.c 12"
cut -d: -f1 "$out/warnings.txt" | LC_ALL=C sort | uniq -c | awk '{print $2, $1}' > "$out/counts.txt"

if [ "${1:-}" = "--update" ]; then
    {
        echo "# Documentation warnings each file may still have (util/doc-lint.sh)."
        echo "# A file that is not listed may have none. After documenting code,"
        echo "# run util/doc-lint.sh --update to lower the numbers."
        echo "# Doxygen $(doxygen --version), $total warnings in total."
        cat "$out/counts.txt"
    } > "$baseline_file"
    echo "Baseline updated: $total warnings in $(wc -l < "$out/counts.txt" | tr -d ' ') files."
    exit $fail
fi

# Compare each file's count with what the baseline allows (0 if not listed):
# prints "over FILE COUNT ALLOWED" or "under FILE COUNT ALLOWED"
awk 'NR == FNR { if ($1 !~ /^#/ && NF == 2) allowed[$1] = $2; next }
     { a = ($1 in allowed) ? allowed[$1] : 0; seen[$1] = 1
       if ($2 > a) print "over", $1, $2, a; else if ($2 < a) print "under", $1, $2, a }
     END { for (f in allowed) if (!(f in seen)) print "under", f, 0, allowed[f] }' \
    "$baseline_file" "$out/counts.txt" | LC_ALL=C sort > "$out/compare.txt"

echo "Doxygen $(doxygen --version): $total warnings"

if grep -q '^over ' "$out/compare.txt"; then
    echo
    echo "New documentation warnings: add /** @brief ... */ comments (and @param /"
    echo "@return for functions) to the new code in these files."
    while read -r _ file count allowed; do
        echo
        echo "$file: $count warnings, $allowed allowed"
        grep -F -- "$file:" "$out/warnings.txt" | sort -t: -k2,2n | sed 's/^/  /'
        if [ -n "${GITHUB_ACTIONS:-}" ]; then
            echo "::error file=$file::$count documentation warnings, $allowed allowed (see the job log)"
        fi
    done < <(grep '^over ' "$out/compare.txt")
    fail=1
elif grep -q '^under ' "$out/compare.txt"; then
    echo "Fewer warnings than the baseline allows in:"
    grep '^under ' "$out/compare.txt" | awk '{print "  " $2 ": " $3 " (was " $4 ")"}'
    echo "Run util/doc-lint.sh --update and commit .github/doxygen-baseline.txt"
    echo "so they stay fixed."
fi

exit $fail
