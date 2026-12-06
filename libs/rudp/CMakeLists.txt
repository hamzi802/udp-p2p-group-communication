find_package(Threads REQUIRED)

add_library(cn_rudp STATIC
    src/channel.cpp
    src/crc32.cpp
    src/handshake.cpp
    src/packet.cpp
    src/reliability.cpp
    src/session.cpp
    src/socket.cpp
    src/transport.cpp
    src/validation.cpp
)
add_library(cn::rudp ALIAS cn_rudp)

target_compile_features(cn_rudp PUBLIC cxx_std_17)
target_compile_options(cn_rudp PRIVATE -Wall -Wextra)
target_include_directories(cn_rudp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(cn_rudp PUBLIC cn::common Threads::Threads)

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
