cmake_minimum_required(VERSION 3.28)
project(FlowLangEngine2D LANGUAGES C)

include(FetchContent)
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
set(SDL_DEPS_SHARED ON CACHE BOOL "" FORCE)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
FetchContent_Declare(SDL3
    URL https://github.com/libsdl-org/SDL/releases/download/release-3.4.20/SDL3-3.4.20.tar.gz
    URL_HASH SHA256=f3bb06f55bed9557227a700af2ea62e49497ebdf58037732a731a5fb3ef8581f)
FetchContent_MakeAvailable(SDL3)

set(processor "${CMAKE_SYSTEM_PROCESSOR}")
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
    set(processor "${CMAKE_OSX_ARCHITECTURES}")
elseif(WIN32 AND CMAKE_GENERATOR_PLATFORM)
    set(processor "${CMAKE_GENERATOR_PLATFORM}")
endif()
string(TOLOWER "${processor}" processor)
if(processor MATCHES "^(aarch64|arm64)$")
    set(arch arm64)
elseif(processor MATCHES "^(x86_64|amd64|x64)$")
    set(arch x64)
else()
    message(FATAL_ERROR "Build Engine2D for one x86-64 or ARM64 target.")
endif()
if(WIN32)
    set(platform windows)
elseif(APPLE)
    set(platform macos)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(platform linux)
else()
    message(FATAL_ERROR "Engine2D supports Windows, Linux, and macOS.")
endif()
set(FLOWLANG_ENGINE_OUTPUT "${CMAKE_CURRENT_SOURCE_DIR}/artifacts" CACHE PATH "Engine2D artifact root")
set(output "${FLOWLANG_ENGINE_OUTPUT}/${platform}-${arch}")

set(engine_sources engine.c render_gl.c render_sdl_gpu.c)
add_library(flow_engine_runtime SHARED ${engine_sources})
add_library(flow_engine_bridge STATIC ${engine_sources})
foreach(target flow_engine_runtime flow_engine_bridge)
    target_link_libraries(${target} PRIVATE SDL3::SDL3-static)
    target_include_directories(${target} PRIVATE "${sdl3_SOURCE_DIR}/src/render")
    target_compile_features(${target} PRIVATE c_std_11)
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${output}/$<0:>"
        LIBRARY_OUTPUT_DIRECTORY "${output}/$<0:>"
        ARCHIVE_OUTPUT_DIRECTORY "${output}/$<0:>"
        C_VISIBILITY_PRESET hidden)
endforeach()
target_compile_definitions(flow_engine_runtime PRIVATE FLOW_ENGINE_DLL)
if(WIN32)
    set_target_properties(flow_engine_runtime PROPERTIES PREFIX "")
    set_target_properties(flow_engine_bridge PROPERTIES PREFIX "" SUFFIX ".lib")
    set(sdl_archive SDL3-static.lib)
else()
    set(sdl_archive libSDL3.a)
endif()

add_custom_target(flow_engine_artifacts ALL
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:SDL3::SDL3-static>" "${output}/${sdl_archive}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${sdl3_SOURCE_DIR}/LICENSE.txt" "${output}/SDL-LICENSE.txt"
    DEPENDS flow_engine_runtime flow_engine_bridge
    VERBATIM)
