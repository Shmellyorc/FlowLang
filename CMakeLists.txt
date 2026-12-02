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

FetchContent_Declare(flow_zstd
    URL "https://codeload.github.com/facebook/zstd/tar.gz/refs/tags/v1.5.7"
    URL_HASH SHA256=37d7284556b20954e56e1ca85b80226768902e2edabd3b649e9e72c0c9012ee3
    SOURCE_SUBDIR no-cmake
)
FetchContent_Declare(flow_monocypher
    URL "https://codeload.github.com/LoupVaillant/Monocypher/tar.gz/refs/tags/4.0.2"
    URL_HASH SHA256=bc1ca30b1b2654e4e7daf2492c0d204200e55137f23fda6b7142fd7d523bd6b4
    SOURCE_SUBDIR no-cmake
)
FetchContent_Declare(flow_utf8proc
    URL "https://codeload.github.com/JuliaStrings/utf8proc/tar.gz/refs/tags/v2.11.0"
    URL_HASH SHA256=c24379b5fa0a429a1f9a3fc23b44a75f2b141a34c09146a529a55d20a5808070
    SOURCE_SUBDIR no-cmake
)
FetchContent_MakeAvailable(flow_zstd flow_monocypher flow_utf8proc)
file(GLOB pack_zstd_sources
    "${flow_zstd_SOURCE_DIR}/lib/common/*.c"
    "${flow_zstd_SOURCE_DIR}/lib/compress/*.c"
    "${flow_zstd_SOURCE_DIR}/lib/decompress/*.c")
add_library(flow_pack_codecs OBJECT ${pack_zstd_sources} "${flow_monocypher_SOURCE_DIR}/src/monocypher.c")
target_compile_definitions(flow_pack_codecs PRIVATE ZSTD_DISABLE_ASM)
target_include_directories(flow_pack_codecs PUBLIC "${flow_zstd_SOURCE_DIR}/lib" "${flow_monocypher_SOURCE_DIR}/src")

add_library(flow_runtime runtime/runtime.c runtime/collection.c runtime/standard.c runtime/console.c runtime/events.c
    runtime/vendor/yyjson/yyjson.c runtime/assetpack.c "${flow_utf8proc_SOURCE_DIR}/utf8proc.c")
target_compile_definitions(flow_runtime PRIVATE YYJSON_READER_DEPTH_LIMIT=256 YYJSON_WRITER_DEPTH_LIMIT=256 UTF8PROC_STATIC)
target_include_directories(flow_runtime PRIVATE "${flow_utf8proc_SOURCE_DIR}")
if(WIN32)
    target_compile_definitions(flow_runtime PRIVATE GC_NOT_DLL)
elseif(UNIX)
    target_link_libraries(flow_runtime PRIVATE m)
endif()
target_link_libraries(flow_runtime PRIVATE bdwgc::gc flow_pack_codecs)

install(TARGETS flow_runtime gc ARCHIVE DESTINATION "${kit_destination}")

# The game kit uses a static SDL3 SDK.
# The Studio target itself has no SDL dependency.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE OR WIN32)
    find_package(SDL3 3.4 CONFIG QUIET COMPONENTS SDL3-static)
    if(TARGET SDL3::SDL3-static)
        if(FLOWLANG_RUNTIME_ONLY)
            enable_language(CXX)
        endif()
        add_library(flow_game STATIC runtime/render/renderer.cpp runtime/render/sdlwindow.cpp
            runtime/render/opengl.cpp runtime/render/game.cpp)
        set(flow_game_renderers "opengl\n")
        target_include_directories(flow_game PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
        target_link_libraries(flow_game PRIVATE SDL3::SDL3-static)
        find_path(FLOWLANG_VULKAN_HEADERS vulkan/vulkan.hpp HINTS "$ENV{VULKAN_SDK}/include")
        find_program(FLOWLANG_GLSLC glslc HINTS "$ENV{VULKAN_SDK}/bin")
        if(FLOWLANG_VULKAN_HEADERS AND FLOWLANG_GLSLC)
            set(shader_dir "${CMAKE_CURRENT_SOURCE_DIR}/runtime/render/shaders")
            foreach(stage IN ITEMS vert frag)
                if(stage STREQUAL "vert")
                    set(shader_symbol flowSpriteVertex)
                else()
                    set(shader_symbol flowSpriteFragment)
                endif()
                set(shader_header "${CMAKE_CURRENT_BINARY_DIR}/shaders/sprite_${stage}.h")
                set(shader_binary "${shader_header}.spv")
                add_custom_command(OUTPUT "${shader_header}"
                    BYPRODUCTS "${shader_binary}"
                    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/shaders"
                    COMMAND "${FLOWLANG_GLSLC}" --target-env=vulkan1.1 "${shader_dir}/sprite.${stage}" -o "${shader_binary}"
                    COMMAND "${CMAKE_COMMAND}" "-DINPUT=${shader_binary}" "-DOUTPUT=${shader_header}"
                        "-DSYMBOL=${shader_symbol}" -P "${shader_dir}/embed.cmake"
                    DEPENDS "${shader_dir}/sprite.${stage}" "${shader_dir}/embed.cmake"
                    VERBATIM)
                target_sources(flow_game PRIVATE "${shader_header}")
            endforeach()
            target_sources(flow_game PRIVATE runtime/render/vulkan.cpp)
            target_include_directories(flow_game PRIVATE "${FLOWLANG_VULKAN_HEADERS}" "${CMAKE_CURRENT_BINARY_DIR}/shaders")
            target_compile_definitions(flow_game PRIVATE FLOWLANG_HAS_VULKAN)
            string(APPEND flow_game_renderers "vulkan\n")
            if(APPLE)
                set(FLOWLANG_MOLTENVK_PACKAGE "" CACHE PATH "Extracted official MoltenVK macOS distribution (the folder containing LICENSE)")
                if(FLOWLANG_MOLTENVK_PACKAGE)
                    set(flow_moltenvk "${FLOWLANG_MOLTENVK_PACKAGE}/MoltenVK/dynamic/dylib/macOS/libMoltenVK.dylib")
                    set(flow_moltenvk_license "${FLOWLANG_MOLTENVK_PACKAGE}/LICENSE")
                    if(NOT EXISTS "${flow_moltenvk}" OR NOT EXISTS "${flow_moltenvk_license}")
                        message(FATAL_ERROR "FLOWLANG_MOLTENVK_PACKAGE must contain the MoltenVK macOS dylib and LICENSE.")
                    endif()
                    install(FILES "${flow_moltenvk}" DESTINATION "${kit_destination}")
                    install(FILES "${flow_moltenvk_license}" DESTINATION "${kit_destination}" RENAME MoltenVK.LICENSE)
                    if(FLOWLANG_PORTABLE_STUDIO AND NOT FLOWLANG_RUNTIME_ONLY)
                        install(FILES "${flow_moltenvk}" DESTINATION "FlowLangStudio.app/Contents/Frameworks")
                        install(FILES "${flow_moltenvk_license}" DESTINATION "FlowLangStudio.app/Contents/Resources" RENAME MoltenVK.LICENSE)
                    endif()
                endif()
            endif()
        endif()
        if(WIN32)
            find_program(FLOWLANG_DXC dxc HINTS "$ENV{VULKAN_SDK}/bin")
            if(FLOWLANG_DXC)
                set(dx_shader "${CMAKE_CURRENT_SOURCE_DIR}/runtime/render/shaders/sprite.hlsl")
                foreach(entry IN ITEMS spriteVertex spritePixel viewportVertex viewportPixel)
                    if(entry MATCHES "Vertex$")
                        set(profile vs_6_0)
                    else()
                        set(profile ps_6_0)
                    endif()
                    string(SUBSTRING "${entry}" 0 1 first)
                    string(TOUPPER "${first}" first)
                    string(SUBSTRING "${entry}" 1 -1 rest)
                    set(dx_header "${CMAKE_CURRENT_BINARY_DIR}/shaders/dx_${entry}.h")
                    add_custom_command(OUTPUT "${dx_header}"
                        BYPRODUCTS "${dx_header}.dxil"
                        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/shaders"
                        COMMAND "${FLOWLANG_DXC}" -T "${profile}" -E "${entry}" -O3 -Fo "${dx_header}.dxil" "${dx_shader}"
                        COMMAND "${CMAKE_COMMAND}" "-DINPUT=${dx_header}.dxil" "-DOUTPUT=${dx_header}"
                            "-DSYMBOL=flowDx${first}${rest}" -P "${CMAKE_CURRENT_SOURCE_DIR}/runtime/render/shaders/embed.cmake"
                        DEPENDS "${dx_shader}" runtime/render/shaders/embed.cmake
                        VERBATIM)
                    target_sources(flow_game PRIVATE "${dx_header}")
                endforeach()
                target_sources(flow_game PRIVATE runtime/render/direct3d12.cpp)
                target_include_directories(flow_game PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/shaders")
                target_compile_definitions(flow_game PRIVATE FLOWLANG_HAS_DIRECT3D12)
                target_link_libraries(flow_game PRIVATE d3d12 dxgi)
                string(APPEND flow_game_renderers "direct3d12\n")
            endif()
        endif()
        install(TARGETS flow_game ARCHIVE DESTINATION "${kit_destination}")
        if(MSVC)
            set(flow_sdl_archive_name flow_sdl3.lib)
        else()
            set(flow_sdl_archive_name libflow_sdl3.a)
        endif()
        install(FILES "$<TARGET_FILE:SDL3::SDL3-static>" DESTINATION "${kit_destination}" RENAME "${flow_sdl_archive_name}")
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/game-renderers.txt" "${flow_game_renderers}")
        install(FILES "${CMAKE_CURRENT_BINARY_DIR}/game-renderers.txt" DESTINATION "${kit_destination}")
    endif()
endif()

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

add_library(flow_storage document/storage.cpp document/data.cpp document/uilayout.cpp)
target_link_libraries(flow_storage PUBLIC flow_document Qt6::Core PRIVATE Qt6::Gui)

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
add_library(flow_debug_expressions execution/debugexpression.cpp)
target_link_libraries(flow_debug_expressions PUBLIC Qt6::Core PRIVATE flow_compiler)
add_executable(flowlang-runner execution/runner.cpp execution/debugger.cpp execution/jitcache.cpp)
target_link_libraries(flowlang-runner PRIVATE flow_storage flow_compiler flow_runtime flow_debug_expressions Threads::Threads)
if(TARGET flow_game)
    target_link_libraries(flowlang-runner PRIVATE flow_game)
    target_compile_definitions(flowlang-runner PRIVATE FLOWLANG_HAS_GAME_RUNTIME)
endif()

add_library(flow_publish execution/publish.cpp execution/bindings.cpp execution/assetpack.cpp)
target_link_libraries(flow_publish PUBLIC flow_storage flow_compiler PRIVATE flow_runtime)
target_include_directories(flow_publish PRIVATE "${flow_zstd_SOURCE_DIR}/lib" "${flow_monocypher_SOURCE_DIR}/src")
target_compile_definitions(flow_publish PRIVATE
    FLOWLANG_PUBLISH_KITS_DIR="${FLOWLANG_PUBLISH_KITS_DIR}"
    FLOWLANG_CLANG_PATH="${FLOWLANG_CLANG}"
    FLOWLANG_LLVM_VERSION="${LLVM_PACKAGE_VERSION}"
    FLOWLANG_RUNTIME_ARCHIVE="$<TARGET_FILE:flow_runtime>"
    FLOWLANG_GC_ARCHIVE="$<TARGET_FILE:gc>"
)
add_dependencies(flow_publish flow_runtime)
if(TARGET flow_game)
    target_compile_definitions(flow_publish PRIVATE FLOWLANG_GAME_ARCHIVE="$<TARGET_FILE:flow_game>"
        FLOWLANG_SDL_ARCHIVE="$<TARGET_FILE:SDL3::SDL3-static>"
        FLOWLANG_GAME_RENDERERS="${CMAKE_CURRENT_BINARY_DIR}/game-renderers.txt")
    if(flow_moltenvk)
        target_compile_definitions(flow_publish PRIVATE FLOWLANG_MOLTENVK_LIBRARY="${flow_moltenvk}"
            FLOWLANG_MOLTENVK_LICENSE="${flow_moltenvk_license}")
    endif()
    add_dependencies(flow_publish flow_game)
endif()

add_executable(flowlang execution/cli.cpp)
target_link_libraries(flowlang PRIVATE flow_publish)
add_dependencies(flowlang flowlang-runner)

qt_add_resources(studio_resources studio/studio_ui.qrc)
add_library(flow_studio ${studio_resources} studio/localization.cpp studio/dialog.cpp studio/window.cpp studio/workspace.cpp studio/projectfiles.cpp studio/assetbrowser.cpp studio/releases.cpp studio/sceneinspector.cpp studio/welcome.cpp studio/projectediting.cpp studio/projecttests.cpp studio/buildprofiles.cpp studio/sheet.cpp studio/theme.cpp studio/icons.cpp studio/catalog.cpp studio/expressionedit.cpp studio/inlineexpression.cpp studio/debugger.cpp studio/breakpoints.cpp studio/profiler.cpp studio/dataeditor.cpp studio/visualdata.cpp studio/pixelart.cpp studio/uidesigner.cpp)
set_target_properties(flow_studio PROPERTIES AUTOMOC ON)
target_link_libraries(flow_studio PUBLIC Qt6::Widgets flow_document PRIVATE flow_publish flow_debug_expressions)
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
    install(FILES "${flow_zstd_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME zstd.txt)
    install(FILES "${flow_monocypher_SOURCE_DIR}/LICENCE.md" DESTINATION licenses RENAME monocypher.md)
    install(FILES "${flow_utf8proc_SOURCE_DIR}/LICENSE.md" DESTINATION licenses RENAME utf8proc.md)
    install(FILES "${bdwgc_SOURCE_DIR}/README.md" DESTINATION licenses RENAME bdwgc.md)
endif()

include(CTest)
if(BUILD_TESTING)
    find_package(Qt6 6.12.1 EXACT CONFIG REQUIRED COMPONENTS Test)
    add_subdirectory(tests)
endif()
