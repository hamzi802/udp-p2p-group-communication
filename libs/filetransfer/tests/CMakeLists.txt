# Owner: M4. Do not replace real feature checks with placeholder passing tests.
add_executable(filetransfer_output_writer_test test_output_writer.cpp)
target_link_libraries(filetransfer_output_writer_test PRIVATE cn::filetransfer)
add_test(NAME filetransfer_output_writer COMMAND filetransfer_output_writer_test)
