add_executable(peer main.cpp peer_app.cpp)
target_link_libraries(peer PRIVATE cn::common cn::rudp cn::membership cn::chat cn::filestore cn::filetransfer)

option(BUILD_PEER_QT "Build the native Qt 6 peer desktop application" OFF)
if(BUILD_PEER_QT)
    find_package(Qt6 REQUIRED COMPONENTS Widgets Network)
    add_executable(peer_qt peer_qt.cpp)
    qt_add_resources(peer_qt peer_fonts
        PREFIX "/peer-fonts"
        BASE "${CMAKE_CURRENT_SOURCE_DIR}/fonts"
        FILES fonts/Lato-Regular.ttf fonts/Lato-Bold.ttf)
    target_compile_features(peer_qt PRIVATE cxx_std_17)
    target_link_libraries(peer_qt PRIVATE Qt6::Widgets Qt6::Network cn::rudp)
    add_dependencies(peer_qt peer)
endif()
