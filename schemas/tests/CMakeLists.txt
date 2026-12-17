# SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
# SPDX-License-Identifier: Apache-2.0

find_package(Python3 COMPONENTS Interpreter)
if (Python3_FOUND)
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" -c "import jsonschema"
        RESULT_VARIABLE MXL_PYTHON_JSONSCHEMA_RESULT
        OUTPUT_QUIET
        ERROR_QUIET
    )
endif()
if (NOT Python3_FOUND OR NOT MXL_PYTHON_JSONSCHEMA_RESULT EQUAL 0)
    message(STATUS "Python 3 with the jsonschema module not found. Skipping the JSON schema tests.")
    return()
endif()

set(MXL_SCHEMAS_DIR "${PROJECT_SOURCE_DIR}/schemas")
set(MXL_SCHEMA_VALIDATE "${CMAKE_CURRENT_SOURCE_DIR}/validate.py")

file(GLOB MXL_FLOW_DEFINITIONS CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/examples/flow-configs/*.json"
    "${PROJECT_SOURCE_DIR}/lib/tests/data/*.json"
)
# The flow definition schema does not describe event flows.
list(FILTER MXL_FLOW_DEFINITIONS EXCLUDE REGEX "/event_flow\\.json$")

add_test(NAME schema-flow-def
    COMMAND "${Python3_EXECUTABLE}" "${MXL_SCHEMA_VALIDATE}" "${MXL_SCHEMAS_DIR}/flow_def.json"
        --cases "${CMAKE_CURRENT_SOURCE_DIR}/flow_def_cases.json"
        ${MXL_FLOW_DEFINITIONS}
)

add_test(NAME schema-domain-def
    COMMAND "${Python3_EXECUTABLE}" "${MXL_SCHEMA_VALIDATE}" "${MXL_SCHEMAS_DIR}/domain_def.json"
        --cases "${CMAKE_CURRENT_SOURCE_DIR}/domain_def_cases.json"
)

add_test(NAME schema-domain-options
    COMMAND "${Python3_EXECUTABLE}" "${MXL_SCHEMA_VALIDATE}" "${MXL_SCHEMAS_DIR}/domain_options.json"
        --cases "${CMAKE_CURRENT_SOURCE_DIR}/domain_options_cases.json"
)
