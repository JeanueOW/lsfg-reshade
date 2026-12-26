add_executable(golden_test main.cpp)
target_link_libraries(golden_test PRIVATE lsfg_core)
add_test(NAME golden COMMAND golden_test WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
set_tests_properties(golden PROPERTIES SKIP_RETURN_CODE 77)
