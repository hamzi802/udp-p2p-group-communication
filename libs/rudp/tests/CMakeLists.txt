cmake_minimum_required(VERSION 3.16)

# Allow both root CMake builds (via cn::rudp) and standalone builds inside libs/rudp/tests/.
if(NOT TARGET cn::rudp)
    project(RudpTests LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    include(CTest)
    find_package(Threads REQUIRED)

    get_filename_component(RUDP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
    add_library(cn_rudp STATIC
        "${RUDP_DIR}/src/channel.cpp"
        "${RUDP_DIR}/src/crc32.cpp"
        "${RUDP_DIR}/src/handshake.cpp"
        "${RUDP_DIR}/src/packet.cpp"
        "${RUDP_DIR}/src/reliability.cpp"
        "${RUDP_DIR}/src/session.cpp"
        "${RUDP_DIR}/src/socket.cpp"
        "${RUDP_DIR}/src/transport.cpp"
        "${RUDP_DIR}/src/validation.cpp"
    )
    add_library(cn::rudp ALIAS cn_rudp)
    target_compile_options(cn_rudp PRIVATE -Wall -Wextra)
    target_include_directories(cn_rudp PUBLIC
        "${RUDP_DIR}/include"
        "${RUDP_DIR}/../common/include"
    )
    target_link_libraries(cn_rudp PUBLIC Threads::Threads)
endif()

add_executable(rudp_codec_crc_tests codec_crc_tests.cpp)
target_link_libraries(rudp_codec_crc_tests PRIVATE cn::rudp)
target_compile_features(rudp_codec_crc_tests PRIVATE cxx_std_17)
target_compile_options(rudp_codec_crc_tests PRIVATE -Wall -Wextra)
add_test(NAME rudp_codec_crc_tests COMMAND rudp_codec_crc_tests)

add_executable(rudp_validation_tests validation_tests.cpp)
target_link_libraries(rudp_validation_tests PRIVATE cn::rudp)
target_compile_features(rudp_validation_tests PRIVATE cxx_std_17)
target_compile_options(rudp_validation_tests PRIVATE -Wall -Wextra)
add_test(NAME rudp_validation_tests COMMAND rudp_validation_tests)

add_executable(rudp_session_handshake_channel_tests session_handshake_channel_tests.cpp)
target_link_libraries(rudp_session_handshake_channel_tests PRIVATE cn::rudp)
target_compile_features(rudp_session_handshake_channel_tests PRIVATE cxx_std_17)
target_compile_options(rudp_session_handshake_channel_tests PRIVATE -Wall -Wextra)
add_test(NAME rudp_session_handshake_channel_tests COMMAND rudp_session_handshake_channel_tests)

add_executable(rudp_window_ack_queue_tests window_ack_queue_tests.cpp)
target_link_libraries(rudp_window_ack_queue_tests PRIVATE cn::rudp)
target_compile_features(rudp_window_ack_queue_tests PRIVATE cxx_std_17)
target_compile_options(rudp_window_ack_queue_tests PRIVATE -Wall -Wextra)
add_test(NAME rudp_window_ack_queue_tests COMMAND rudp_window_ack_queue_tests)

add_executable(rudp_reliability_flow_tests reliability_flow_tests.cpp)
target_link_libraries(rudp_reliability_flow_tests PRIVATE cn::rudp)
target_compile_features(rudp_reliability_flow_tests PRIVATE cxx_std_17)
target_compile_options(rudp_reliability_flow_tests PRIVATE -Wall -Wextra)
add_test(NAME rudp_reliability_flow_tests COMMAND rudp_reliability_flow_tests)

add_executable(rudp_transport_integration_tests transport_integration_tests.cpp)
target_link_libraries(rudp_transport_integration_tests PRIVATE cn::rudp)
target_compile_features(rudp_transport_integration_tests PRIVATE cxx_std_17)
target_compile_options(rudp_transport_integration_tests PRIVATE -Wall -Wextra)
add_test(NAME rudp_transport_integration_tests COMMAND rudp_transport_integration_tests)
