# Ratchet gate: the registered test count must never drop below the
# baseline recorded in baseline_count.txt (registered skips are not
# applicable here: every entry must run).
if(NOT DEFINED TEST_FILE OR NOT DEFINED BASELINE_FILE)
  message(FATAL_ERROR "count_gate requires TEST_FILE and BASELINE_FILE")
endif()
file(STRINGS "${TEST_FILE}" _lines REGEX "^add_test\\(")
list(LENGTH _lines _count)
file(STRINGS "${BASELINE_FILE}" _baseline_lines)
list(GET _baseline_lines 0 _baseline)
string(STRIP "${_baseline}" _baseline)
message(STATUS "registered tests: ${_count}, baseline: ${_baseline}")
if(_count LESS _baseline)
  message(FATAL_ERROR "test count regressed below baseline")
endif()

