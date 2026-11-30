add_executable(flowlang_tests workflow.cpp)
set_target_properties(flowlang_tests PROPERTIES AUTOMOC ON)
target_link_libraries(flowlang_tests PRIVATE flow_studio flow_storage flow_compiler Qt6::Test)

add_test(NAME flowlang_workflow COMMAND flowlang_tests)
set_tests_properties(flowlang_workflow PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 60
)

find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME flowlang_published_inventory
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/published_inventory.py"
                --flowlang "$<TARGET_FILE:flowlang>" --target "${flowlang_target}")
    set_tests_properties(flowlang_published_inventory PROPERTIES TIMEOUT 90)
    add_test(NAME flowlang_published_audit
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/published_inventory.py"
                --flowlang "$<TARGET_FILE:flowlang>" --target "${flowlang_target}" --example inventory-audit)
    set_tests_properties(flowlang_published_audit PROPERTIES TIMEOUT 90)
endif()
