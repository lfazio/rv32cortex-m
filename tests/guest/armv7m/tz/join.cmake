# SPDX-License-Identifier: Apache-2.0
# join.cmake - the files of IN one after another, in OUT.
execute_process(COMMAND ${CMAKE_COMMAND} -E cat ${IN}
                OUTPUT_FILE "${OUT}" RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
    file(REMOVE "${OUT}")
    message(FATAL_ERROR "join: could not read ${IN}")
endif()
