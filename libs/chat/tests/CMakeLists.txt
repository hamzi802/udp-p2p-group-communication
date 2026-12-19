add_executable(chat_tests chat_tests.cpp)
target_link_libraries(chat_tests PRIVATE cn::chat)
add_test(NAME chat_fans_out_to_other_peers COMMAND chat_tests)
