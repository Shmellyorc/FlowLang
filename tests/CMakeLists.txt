add_executable(flowlang_tests workflow.cpp)
set_target_properties(flowlang_tests PROPERTIES AUTOMOC ON)
target_link_libraries(flowlang_tests PRIVATE flow_studio flow_storage flow_compiler flow_publish Qt6::Test)

add_test(NAME flowlang_workflow COMMAND flowlang_tests)
set_tests_properties(flowlang_workflow PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 60
)

add_test(NAME flowlang_test_inventory_audit
    COMMAND flowlang test "${PROJECT_SOURCE_DIR}/examples/inventory-audit/Inventory Audit.project")
add_test(NAME flowlang_test_raylib_workshop
    COMMAND flowlang test "${PROJECT_SOURCE_DIR}/examples/raylib-workshop/Raylib Workshop.project")
set_tests_properties(flowlang_test_inventory_audit flowlang_test_raylib_workshop PROPERTIES TIMEOUT 90)
if(TARGET flow_game)
    add_test(NAME flowlang_test_opengl_workshop
        COMMAND flowlang test "${PROJECT_SOURCE_DIR}/examples/opengl-workshop/OpenGL Workshop.project")
    set_tests_properties(flowlang_test_opengl_workshop PROPERTIES TIMEOUT 90)
endif()

find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME flowlang_jit_cache
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/jit_cache.py"
                "$<TARGET_FILE:flowlang-runner>" "${CMAKE_CURRENT_BINARY_DIR}")
    set_tests_properties(flowlang_jit_cache PROPERTIES TIMEOUT 60)
    add_test(NAME flowlang_test_cli_failures
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/project_test_cli.py" "$<TARGET_FILE:flowlang>")
    set_tests_properties(flowlang_test_cli_failures PROPERTIES TIMEOUT 30)
    add_test(NAME flowlang_published_inventory
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/published_inventory.py"
                --flowlang "$<TARGET_FILE:flowlang>" --target "${flowlang_target}")
    set_tests_properties(flowlang_published_inventory PROPERTIES TIMEOUT 90)
    add_test(NAME flowlang_published_audit
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/published_inventory.py"
                --flowlang "$<TARGET_FILE:flowlang>" --target "${flowlang_target}" --example inventory-audit)
    set_tests_properties(flowlang_published_audit PROPERTIES TIMEOUT 90)
endif()

# The graphics check runs explicitly on machines with a window system and drivers.
if(TARGET flow_game)
    add_executable(flowlang_workshop_graphics EXCLUDE_FROM_ALL workshop_graphics.cpp)
    target_link_libraries(flowlang_workshop_graphics PRIVATE flow_studio Qt6::Test)
endif()
