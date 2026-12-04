#!/usr/bin/env bash
# scripts/ci-descriptor-census-notes.sh <build directory>
#
# What the descriptor census of the close-after-peer fixtures NOTED in the ctest run that just ended, and failed
# nothing for (tests/io/shared/close_after_peer_support.h, `DescriptorCensus`; Huly QB-1283, review 51 m1): another
# thread's descriptor, open for an instant as a case started or ended, or one closed under a case that the census
# could not call the process's own. Such a line is the output of a PASSING test: `ctest --output-on-failure` prints it
# nowhere and the JUnit report of a lane is parsed in the job, never uploaded, so no line of it reached a CI log.
# CTest's own log of the run, Testing/Temporary/LastTest.log, holds every test's output, passing ones included.
#
# Prints each note with the ctest entry and the case that wrote it (the first forty), then their count -- 0 when there
# are none. A note is no failure and neither is this step, whatever it finds -- no log, an unreadable one: the count
# is for a person to read, and a count that grows on one platform is a transient worth naming. Always exits 0. Where it
# finds no log, or cannot read one, it says so as a GitHub annotation too (`::warning::`, in the run's summary): a lane
# whose ctest never ran -- its build failed, the suite was skipped -- is not a step that counted nothing (review 52 d8).
set -u
log="${1:-.}/Testing/Temporary/LastTest.log"
if [ ! -f "$log" ]; then
  echo "the descriptor census: no ${log} -- no ctest run wrote one here"
  echo "::warning title=descriptor census::no ${log} -- no ctest run wrote one here: no note of this lane was counted"
  exit 0
fi
awk '
  /^[0-9]+\/[0-9]+ Test: /                { entry = $3 }
  /^\[ RUN      \] /                      { testcase = $4 }
  /\[   NOTE   \] the descriptor census:/ { if (++notes <= 40) print "  " entry " " testcase ": " substr($0, 1, 700) }
  END { print "the descriptor census: " notes + 0 " note(s) in " FILENAME }
' "$log" || {
  echo "the descriptor census: ${log} could not be read"
  echo "::warning title=descriptor census::${log} could not be read: no note of this lane was counted"
}
exit 0
