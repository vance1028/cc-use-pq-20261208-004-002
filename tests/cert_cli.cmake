cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED PROGRAM OR NOT DEFINED PYTHON OR NOT DEFINED SOURCE OR NOT DEFINED WORK)
    message(FATAL_ERROR "Specify PROGRAM, PYTHON, SOURCE and WORK")
endif()
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")

function(run_cert name plan outdir)
    execute_process(COMMAND "${PROGRAM}" "${plan}" --certify "${outdir}" ${ARGN}
        RESULT_VARIABLE status OUTPUT_VARIABLE report ERROR_VARIABLE err TIMEOUT 120)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "${name} certify failed (${status})\n${report}\n${err}")
    endif()
    set(report "${report}" PARENT_SCOPE)
    set(err "${err}" PARENT_SCOPE)
endfunction()

function(crosscheck name plan certdir)
    execute_process(COMMAND "${PYTHON}" -I "${SOURCE}/tools/cert_reference.py"
        crosscheck "${plan}" "${certdir}"
        RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 300)
    message(STATUS "${name} reference: ${out}")
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "${name} independent reference mismatch:\n${out}\n${err}")
    endif()
endfunction()

set(mixed "${SOURCE}/fixtures/cert_mixed.plan")
run_cert(mixed "${mixed}" "${WORK}/mixed")
if(NOT report MATCHES "feasible_scenarios=8181 simulated=8181 complete=1")
    message(FATAL_ERROR "mixed scenario accounting wrong:\n${report}")
endif()
if(NOT report MATCHES "check_a mixed " OR NOT report MATCHES "bulk_b all_accepted "
   OR NOT report MATCHES "still_b zero_delivery ")
    message(FATAL_ERROR "mixed certificate classes wrong:\n${report}")
endif()
crosscheck(mixed "${mixed}" "${WORK}/mixed")

set(two "${SOURCE}/fixtures/cert_two_periods.plan")
run_cert(two-periods "${two}" "${WORK}/two")
if(NOT report MATCHES "feasible_scenarios=420 simulated=420 complete=1")
    message(FATAL_ERROR "cross-period product accounting wrong:\n${report}")
endif()
crosscheck(two-periods "${two}" "${WORK}/two")

# Budget truncation must publish an explicit undetermined certificate with the
# verified ranges rather than a definitive class.
run_cert(budget "${mixed}" "${WORK}/partial" --max-scenarios 3)
file(READ "${WORK}/partial/certificate.json" json)
if(NOT json MATCHES "\"complete\": false" OR NOT json MATCHES
   "\"certificate_class\": \"undetermined_budget\"")
    message(FATAL_ERROR "budget-limited certificate must stay undetermined:\n${json}")
endif()
execute_process(COMMAND "${PYTHON}" -I "${SOURCE}/tools/cert_reference.py"
    check-partial "${mixed}" "${WORK}/partial"
    RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 300)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "partial verified-range check failed:\n${out}\n${err}")
endif()
message(STATUS "budget partial certificate accepted")

# Unbalanceable data is a pre-run conflict: nonzero status, diagnostic, no dir.
set(conflict "${SOURCE}/fixtures/cert_conflict.plan")
execute_process(COMMAND "${PROGRAM}" "${conflict}" --certify "${WORK}/conflict"
    RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
if(NOT status EQUAL 1 OR NOT err MATCHES "conflict" OR EXISTS "${WORK}/conflict")
    message(FATAL_ERROR "conflict case mishandled status=${status}\n${out}\n${err}")
endif()
message(STATUS "conflict reported before replay: ${err}")

# The established small handoff fixture (fixtures/handoff.plan is the
# west/east/mix/depot case used by tests/cli.cmake) keeps its original window
# dispositions through the uniform certificate mode with one interpretation.
set(handoff "${SOURCE}/fixtures/handoff.plan")
run_cert(handoff "${handoff}" "${WORK}/handoff-cert")
file(READ "${WORK}/handoff-cert/certificates.csv" certs)
if(NOT certs MATCHES "first,depot_draw,130000,1820000," OR
   NOT certs MATCHES "flush_east,east_draw,3500000,5400000," OR
   NOT certs MATCHES "stopped,depot_draw,5880000,6068000,")
    message(FATAL_ERROR "handoff certificate lost the established windows:\n${certs}")
endif()
if(NOT report MATCHES "first all_accepted" OR NOT report MATCHES "stopped zero_delivery")
    message(FATAL_ERROR "handoff certificate dispositions differ from the deterministic run")
endif()

# The large 262144-cell reversal fixture (fixtures/resources.plan, used by
# tools/acceptance.cmake) must also certify through the same replay engine.
set(resources "${SOURCE}/fixtures/resources.plan")
run_cert(resources "${resources}" "${WORK}/resources-cert")
file(READ "${WORK}/resources-cert/certificates.csv" bigcerts)
if(NOT bigcerts MATCHES "send,far_draw,100000,990000," OR
   NOT bigcerts MATCHES "receive,near_draw,890000,1600000,")
    message(FATAL_ERROR "large-grid certificate lost the reversal windows")
endif()
message(STATUS "cert-cli acceptance passed")
