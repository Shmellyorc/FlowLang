cmake_minimum_required(VERSION 3.28)
option(FLOWLANG_RUNTIME_ONLY "Build a publishing runtime kit without Qt or LLVM libraries" OFF)
option(FLOWLANG_PORTABLE_STUDIO "Install Studio with the Qt and LLVM tools it uses" OFF)
if(FLOWLANG_RUNTIME_ONLY)
    project(FlowLang VERSION 0.1.0 LANGUAGES C)
else()
    project(FlowLang VERSION 0.1.0 LANGUAGES C CXX)
endif()

set(target_processor "${CMAKE_SYSTEM_PROCESSOR}")
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
    if(CMAKE_OSX_ARCHITECTURES MATCHES ";")
        message(FATAL_ERROR "Configure separate Intel and Apple Silicon FlowLang builds.")
    endif()
    set(target_processor "${CMAKE_OSX_ARCHITECTURES}")
elseif(WIN32 AND CMAKE_GENERATOR_PLATFORM)
    set(target_processor "${CMAKE_GENERATOR_PLATFORM}")
endif()
string(TOLOWER "${target_processor}" target_processor)
if(target_processor MATCHES "^(aarch64|arm64)$")
    set(target_arch "arm64")
elseif(target_processor MATCHES "^(amd64|x86_64|x64)$")
    set(target_arch "x64")
else()
    message(FATAL_ERROR "FlowLang requires x86-64 or ARM64.")
endif()
if(APPLE)
    set(target_os "macos")
    if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
        set(CMAKE_OSX_DEPLOYMENT_TARGET "14.4")
    endif()
elseif(WIN32)
    set(target_os "windows")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(target_os "linux")
else()
    message(FATAL_ERROR "FlowLang publishes to Windows, Linux, and macOS.")
endif()
set(flowlang_target "${target_os}-${target_arch}")
set(FLOWLANG_PUBLISH_KITS_DIR "" CACHE PATH "Default path to local cross-publishing kits")
set(kit_destination "share/flowlang/kits/${flowlang_target}")
if(APPLE AND FLOWLANG_PORTABLE_STUDIO AND NOT FLOWLANG_RUNTIME_ONLY)
    set(kit_destination "FlowLangStudio.app/Contents/Resources/${kit_destination}")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

include(FetchContent)
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
set(BUILD_SHARED_LIBS OFF)
set(build_cord OFF)
set(enable_docs OFF)
set(install_headers OFF)
if(APPLE)
    # Darwin registers writable sections from loaded frameworks as GC roots.
    # The graphics and audio frameworks can exceed the default root table.
    set(enable_large_config ON)
endif()
FetchContent_Declare(bdwgc
    URL "https://github.com/bdwgc/bdwgc/releases/download/v8.2.12/gc-8.2.12.tar.gz"
    URL_HASH SHA256=42e5194ad06ab6ffb806c83eb99c03462b495d979cda782f3c72c08af833cd4e
    EXCLUDE_FROM_ALL
)
FetchContent_MakeAvailable(bdwgc)
if(MSVC)
    # BDWGC uses libatomic_ops headers with the MSVC C compiler.
    FetchContent_Declare(libatomic_ops
        URL "https://github.com/bdwgc/libatomic_ops/releases/download/v7.10.0/libatomic_ops-7.10.0.tar.gz"
        URL_HASH SHA256=0db3ebff755db170f65e74a64ec4511812e9ee3185c232eeffeacd274190dfb0
        SOURCE_SUBDIR headers-only
    )
    FetchContent_MakeAvailable(libatomic_ops)
    target_include_directories(gc PRIVATE "${libatomic_ops_SOURCE_DIR}/src")
endif()

add_library(flow_runtime runtime/runtime.c runtime/collection.c runtime/standard.c runtime/console.c runtime/events.c
    runtime/vendor/yyjson/yyjson.c)
target_compile_definitions(flow_runtime PRIVATE YYJSON_READER_DEPTH_LIMIT=256 YYJSON_WRITER_DEPTH_LIMIT=256)
if(WIN32)
    target_compile_definitions(flow_runtime PRIVATE GC_NOT_DLL)
elseif(UNIX)
    target_link_libraries(flow_runtime PRIVATE m)
endif()
target_link_libraries(flow_runtime PRIVATE bdwgc::gc)

install(TARGETS flow_runtime gc ARCHIVE DESTINATION "${kit_destination}")
if(FLOWLANG_RUNTIME_ONLY)
    return()
endif()

find_package(Qt6 6.12.1 EXACT CONFIG REQUIRED COMPONENTS Widgets)
if(WIN32)
    # LLVM's Findzstd cannot distinguish a static zstd.lib from an import library.
    find_package(zstd CONFIG QUIET)
endif()
find_package(LLVM 23.1.6 EXACT CONFIG REQUIRED)
if(NOT LLVM_PACKAGE_VERSION STREQUAL "23.1.6")
    message(FATAL_ERROR "FlowLang requires the final LLVM 23.1.6 release.")
endif()
find_program(FLOWLANG_CLANG NAMES clang clang.exe PATHS "${LLVM_TOOLS_BINARY_DIR}"
             NO_DEFAULT_PATH REQUIRED)

add_library(flow_document document/document.cpp)
target_include_directories(flow_document PUBLIC "${PROJECT_SOURCE_DIR}")

add_library(flow_storage document/storage.cpp document/data.cpp)
target_link_libraries(flow_storage PUBLIC flow_document Qt6::Core)

add_library(flow_compiler compiler/analysis.cpp compiler/expression.cpp compiler/lower.cpp compiler/native.cpp compiler/refactor.cpp compiler/target.cpp)
target_link_libraries(flow_compiler PUBLIC flow_document)
target_compile_definitions(flow_compiler PRIVATE FLOWLANG_HOST_TARGET="${flowlang_target}")
foreach(required_target IN ITEMS X86 AArch64)
    if(NOT required_target IN_LIST LLVM_TARGETS_TO_BUILD)
        message(FATAL_ERROR "The LLVM SDK must contain both X86 and AArch64 backends.")
    endif()
endforeach()
target_include_directories(flow_compiler SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
separate_arguments(llvm_definitions NATIVE_COMMAND "${LLVM_DEFINITIONS}")
target_compile_options(flow_compiler PRIVATE ${llvm_definitions})
if(NOT LLVM_ENABLE_RTTI)
    if(MSVC)
        target_compile_options(flow_compiler PRIVATE /GR-)
    else()
        target_compile_options(flow_compiler PRIVATE -fno-rtti)
    endif()
endif()
if(TARGET LLVM)
    target_link_libraries(flow_compiler PRIVATE LLVM)
else()
    llvm_map_components_to_libnames(llvm_libraries native nativecodegen X86 AArch64 orcjit passes)
    target_link_libraries(flow_compiler PRIVATE ${llvm_libraries})
endif()

find_package(Threads REQUIRED)
add_executable(flowlang-runner execution/runner.cpp execution/debugger.cpp)
target_link_libraries(flowlang-runner PRIVATE flow_storage flow_compiler flow_runtime Threads::Threads)

add_library(flow_publish execution/publish.cpp execution/bindings.cpp)
target_link_libraries(flow_publish PUBLIC flow_storage flow_compiler)
target_compile_definitions(flow_publish PRIVATE
    FLOWLANG_PUBLISH_KITS_DIR="${FLOWLANG_PUBLISH_KITS_DIR}"
    FLOWLANG_CLANG_PATH="${FLOWLANG_CLANG}"
    FLOWLANG_LLVM_VERSION="${LLVM_PACKAGE_VERSION}"
    FLOWLANG_RUNTIME_ARCHIVE="$<TARGET_FILE:flow_runtime>"
    FLOWLANG_GC_ARCHIVE="$<TARGET_FILE:gc>"
)
add_dependencies(flow_publish flow_runtime)

add_executable(flowlang execution/cli.cpp)
target_link_libraries(flowlang PRIVATE flow_publish)

add_library(flow_studio studio/window.cpp studio/sheet.cpp studio/theme.cpp studio/icons.cpp studio/catalog.cpp studio/expressionedit.cpp studio/inlineexpression.cpp studio/debugger.cpp studio/profiler.cpp studio/dataeditor.cpp studio/materialeditor.cpp)
set_target_properties(flow_studio PROPERTIES AUTOMOC ON)
target_link_libraries(flow_studio PUBLIC Qt6::Widgets flow_document PRIVATE flow_publish)
target_compile_definitions(flow_studio PRIVATE
    FLOWLANG_VERSION="${PROJECT_VERSION}"
    FLOWLANG_EXAMPLES_PATH="${PROJECT_SOURCE_DIR}/examples"
    FLOWLANG_CLANG_PATH="${FLOWLANG_CLANG}"
    FLOWLANG_RUNNER_PATH="$<TARGET_FILE:flowlang-runner>"
    FLOWLANG_RUNTIME_ARCHIVE="$<TARGET_FILE:flow_runtime>"
    FLOWLANG_GC_ARCHIVE="$<TARGET_FILE:gc>"
)
add_dependencies(flow_studio flowlang-runner flow_runtime)

qt_add_executable(FlowLangStudio WIN32 MACOSX_BUNDLE studio/main.cpp)
target_link_libraries(FlowLangStudio PRIVATE flow_studio)

set(studio_bin bin)
set(studio_examples "share/flowlang/examples")
if(APPLE AND FLOWLANG_PORTABLE_STUDIO)
    set(studio_bin "FlowLangStudio.app/Contents/MacOS")
    set(studio_examples "FlowLangStudio.app/Contents/Resources/${studio_examples}")
endif()
install(TARGETS FlowLangStudio flowlang-runner flowlang RUNTIME DESTINATION "${studio_bin}" BUNDLE DESTINATION .)
install(DIRECTORY examples/ DESTINATION "${studio_examples}")

if(FLOWLANG_PORTABLE_STUDIO)
    set(clang_name "clang${CMAKE_EXECUTABLE_SUFFIX}")
    file(REAL_PATH "${FLOWLANG_CLANG}" packaged_clang)
    install(PROGRAMS "${packaged_clang}" DESTINATION "${studio_bin}" RENAME "${clang_name}")
    if(NOT APPLE)
        if(WIN32)
            set(lld_name lld-link.exe)
        else()
            set(lld_name ld.lld)
        endif()
        find_program(FLOWLANG_LLD NAMES "${lld_name}" PATHS "${LLVM_TOOLS_BINARY_DIR}" NO_DEFAULT_PATH REQUIRED)
        file(REAL_PATH "${FLOWLANG_LLD}" packaged_lld)
        install(PROGRAMS "${packaged_lld}" DESTINATION "${studio_bin}" RENAME "${lld_name}")
    endif()
    if(APPLE)
        set_target_properties(FlowLangStudio flowlang-runner flowlang PROPERTIES
            INSTALL_RPATH "@executable_path/../Frameworks;${LLVM_LIBRARY_DIRS}")
        if(TARGET Qt6::QOffscreenIntegrationPlugin)
            install(FILES "$<TARGET_FILE:Qt6::QOffscreenIntegrationPlugin>"
                DESTINATION "FlowLangStudio.app/Contents/PlugIns/platforms")
        endif()
        qt_generate_deploy_script(OUTPUT_SCRIPT studio_deploy CONTENT "
            qt6_deploy_runtime_dependencies(
                EXECUTABLE FlowLangStudio.app NO_TRANSLATIONS
                ADDITIONAL_EXECUTABLES
                    \"${studio_bin}/flowlang-runner\" \"${studio_bin}/flowlang\" \"${studio_bin}/${clang_name}\")
        ")
    elseif(WIN32)
        qt_generate_deploy_script(OUTPUT_SCRIPT studio_deploy CONTENT "
            qt6_deploy_runtime_dependencies(
                EXECUTABLE \"$<TARGET_FILE:FlowLangStudio>\"
                GENERATE_QT_CONF NO_TRANSLATIONS INCLUDE_PLUGINS qoffscreen
                ADDITIONAL_EXECUTABLES \"$<TARGET_FILE:flowlang-runner>\" \"$<TARGET_FILE:flowlang>\")
        ")
    else()
        set_target_properties(FlowLangStudio flowlang-runner flowlang PROPERTIES INSTALL_RPATH "$ORIGIN/../lib")
        qt_generate_deploy_script(OUTPUT_SCRIPT studio_deploy CONTENT "
            qt6_deploy_runtime_dependencies(
                EXECUTABLE \"$<TARGET_FILE:FlowLangStudio>\"
                GENERATE_QT_CONF NO_TRANSLATIONS INCLUDE_PLUGINS qoffscreen
                ADDITIONAL_EXECUTABLES \"$<TARGET_FILE:flowlang-runner>\" \"${FLOWLANG_CLANG}\" \"${FLOWLANG_LLD}\")
        ")
    endif()
    install(SCRIPT "${studio_deploy}")
    if(WIN32)
        # Qt's deployer stages Qt DLLs and plugins. LLVM's DLL CRT build also
        # needs the compression and XML libraries from the matching Windows SDK.
        install(DIRECTORY "${LLVM_TOOLS_BINARY_DIR}/" DESTINATION "${studio_bin}" FILES_MATCHING
            PATTERN "zlib.dll" PATTERN "zstd.dll" PATTERN "libzstd.dll" PATTERN "libxml2.dll"
            PATTERN "iconv.dll" PATTERN "charset.dll" PATTERN "liblzma.dll"
            PATTERN "msvcp140*.dll" PATTERN "vcruntime140*.dll" PATTERN "concrt140.dll")
    endif()
    if(APPLE)
        install(CODE [[
            execute_process(COMMAND /usr/bin/codesign --force --deep --sign -
                "${CMAKE_INSTALL_PREFIX}/FlowLangStudio.app" COMMAND_ERROR_IS_FATAL ANY)
        ]])
    endif()
    install(FILES docs/studio-distribution.md DESTINATION . RENAME Readme.md)
    install(FILES runtime/vendor/yyjson/LICENSE DESTINATION licenses RENAME yyjson.txt)
    install(FILES "${bdwgc_SOURCE_DIR}/README.md" DESTINATION licenses RENAME bdwgc.md)
endif()

include(CTest)
if(BUILD_TESTING)
    find_package(Qt6 6.12.1 EXACT CONFIG REQUIRED COMPONENTS Test)
    add_subdirectory(tests)
endif()
