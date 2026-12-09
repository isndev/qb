#!/usr/bin/env bash
# QB-1283 round 66, I5 (review 64-B i5): a probe for any Debian or Ubuntu host with apt -- no root, no network: apt-cache
# reads a list of its own and keys its sources before any fetch. It asks whether apt reads a flat entry whose joined
# Release URL is the source's own -- `https://apt.llvm.org/ <codename>/dists/<suite>/` -- as the SAME source as
# `https://apt.llvm.org/<codename>/ <suite> main`: two keyrings of different paths are then refused together
# ("Conflicting values set for option Signed-By"). Two controls bound it: the same URI twice under two keyrings (the
# conflict: the probe sees one), and `//<codename>/`, measured as another source in round 64's lab (no conflict). The
# keyrings are two empty files of its own, so no existence check of apt's can answer in the place of its key. Prints one
# verdict line per pair, with apt's own first lines; exit 0 whatever the I5 answers, 2 when a control does not answer as
# measured (then it reads nothing).
set -uo pipefail
code="${1:-noble}"
suite="llvm-toolchain-${code}-22"
work="$(mktemp -d)"
trap 'rm -rf "${work}"' EXIT
mkdir -p "${work}/lists/partial"
: > "${work}/a.gpg"
: > "${work}/b.gpg"
a="signed-by=${work}/a.gpg"
b="signed-by=${work}/b.gpg"
echo "probe I5: $(apt-cache --version 2>/dev/null | head -n 1), codename ${code}"
ask() { # <label> <first entry> <second entry>: 0 when apt reads the two as ONE source
  printf '%s\n%s\n' "$2" "$3" > "${work}/two.list"
  local out
  out="$(LC_ALL=C apt-cache -o Dir::Etc::sourcelist="${work}/two.list" -o Dir::Etc::sourceparts=- \
    -o Dir::State::Lists="${work}/lists" -o Dir::Cache::pkgcache= -o Dir::Cache::srcpkgcache= policy 2>&1)"
  printf '  %s\n    %s\n    %s\n' "$1:" "$2" "$3"
  grep -E '^(E|W): ' <<< "${out}" | head -n 3 | sed 's/^/    apt: /'
  if grep -q "Conflicting values set for option Signed-By" <<< "${out}"; then
    echo "  => ONE source to apt"
    return 0
  fi
  echo "  => two sources to apt (no conflict)"
  return 1
}
fail=0
ask "control, the same URI twice" "deb [${a}] https://apt.llvm.org/${code}/ ${suite} main" \
  "deb [${b}] https://apt.llvm.org/${code}/ ${suite} main" || fail=2
ask "control, //<codename>/ (another source, round 64)" "deb [${a}] https://apt.llvm.org/${code}/ ${suite} main" \
  "deb [${b}] https://apt.llvm.org//${code}/ ${suite} main" && fail=2
ask "I5, the flat entry joined to the source's own URL" "deb [${a}] https://apt.llvm.org/${code}/ ${suite} main" \
  "deb [${b}] https://apt.llvm.org/ ${code}/dists/${suite}/"
ask "I5, the flat entry split at dists/" "deb [${a}] https://apt.llvm.org/${code}/ ${suite} main" \
  "deb [${b}] https://apt.llvm.org/${code}/dists/ ${suite}/"
[[ ${fail} -eq 0 ]] || echo "probe I5: a control did not answer as measured -- the probe reads nothing here"
exit "${fail}"
