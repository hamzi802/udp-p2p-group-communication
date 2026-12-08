string(REPEAT "x" 1152 full_message)
set(fixture "${CMAKE_CURRENT_BINARY_DIR}/peer-cli-line-endings")
file(MAKE_DIRECTORY "${fixture}")
file(WRITE "${fixture}/stdin.txt" "${full_message}\r\n${full_message}x\r\n/peers\r")

execute_process(
    COMMAND "${PEER}" --port 0 --data-dir "${fixture}/data"
    INPUT_FILE "${fixture}/stdin.txt"
    RESULT_VARIABLE status
    OUTPUT_VARIABLE output
    ERROR_VARIABLE errors
    TIMEOUT 5)

if(NOT status STREQUAL "0" OR
   NOT output MATCHES "No active peers\nActive peers \\(0\\)\n" OR
   NOT errors STREQUAL "Chat line exceeds 1152 bytes\n")
    message(FATAL_ERROR "Unexpected CLI output (exit ${status})\n${output}${errors}")
endif()
