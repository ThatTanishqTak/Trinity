# Vendor CMakeLists.txt

set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_FOLDER "Vendor")

set(TRINITY_VENDOR_TARGETS "")

function(trinity_vendor_set name value)
    set(${name} "${value}" CACHE INTERNAL "")
endfunction()

function(trinity_vendor_directory name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "SUBDIRECTORY" "")
    set(source_dir "${CMAKE_CURRENT_SOURCE_DIR}/${name}")
    if(arg_SUBDIRECTORY)
        string(APPEND source_dir "/${arg_SUBDIRECTORY}")
    endif()
    if(NOT EXISTS "${source_dir}/CMakeLists.txt")
        message(FATAL_ERROR
            "Dependency '${name}' is missing (${source_dir}).\n"
            "Run Scripts/Bootstrap.ps1 (Windows) or Scripts/Bootstrap.sh (Linux/macOS) from the repository root.")
    endif()
    add_subdirectory("${source_dir}" "${CMAKE_CURRENT_BINARY_DIR}/${name}" EXCLUDE_FROM_ALL SYSTEM)
endfunction()

function(trinity_vendor_require name file)
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${name}/${file}")
        message(FATAL_ERROR
            "Dependency '${name}' is missing (${CMAKE_CURRENT_SOURCE_DIR}/${name}).\n"
            "Run Scripts/Bootstrap.ps1 (Windows) or Scripts/Bootstrap.sh (Linux/macOS) from the repository root.")
    endif()
endfunction()

# --- Core -------------------------------------------------------------------------------------

# spdlog - logging. Uses std::format so engine types need one formatter, not an fmt one as well.
trinity_vendor_set(SPDLOG_USE_STD_FORMAT ON)
trinity_vendor_set(SPDLOG_BUILD_EXAMPLE OFF)
trinity_vendor_set(SPDLOG_INSTALL OFF)
trinity_vendor_directory(spdlog)
list(APPEND TRINITY_VENDOR_TARGETS spdlog)

# glm - math, header-only.
trinity_vendor_set(GLM_BUILD_LIBRARY OFF)
trinity_vendor_set(GLM_BUILD_TESTS OFF)
trinity_vendor_set(GLM_BUILD_INSTALL OFF)
trinity_vendor_directory(glm)

# EnTT - ECS, header-only.
trinity_vendor_directory(entt)

# yaml-cpp - scene and project serialisation.
trinity_vendor_set(YAML_CPP_BUILD_TOOLS OFF)
trinity_vendor_set(YAML_CPP_BUILD_TESTS OFF)
trinity_vendor_set(YAML_CPP_BUILD_CONTRIB OFF)
trinity_vendor_set(YAML_CPP_INSTALL OFF)
trinity_vendor_set(YAML_CPP_FORMAT_SOURCE OFF)
trinity_vendor_set(YAML_BUILD_SHARED_LIBS OFF)
trinity_vendor_directory(yaml-cpp)
list(APPEND TRINITY_VENDOR_TARGETS yaml-cpp)

# --- Physics ----------------------------------------------------------------------------------

# Jolt - 3D physics.
trinity_vendor_set(OVERRIDE_CXX_FLAGS OFF)
trinity_vendor_set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF)
trinity_vendor_set(INTERPROCEDURAL_OPTIMIZATION OFF)
trinity_vendor_set(ENABLE_ALL_WARNINGS OFF)
trinity_vendor_set(ENABLE_INSTALL OFF)
trinity_vendor_set(CPP_RTTI_ENABLED ON)
trinity_vendor_set(CPP_EXCEPTIONS_ENABLED ON)
trinity_vendor_set(JPH_USE_DX12 OFF)
trinity_vendor_set(JPH_USE_VK OFF)
trinity_vendor_set(JPH_USE_MTL OFF)
trinity_vendor_set(JPH_USE_CPU_COMPUTE OFF)
trinity_vendor_set(DEBUG_RENDERER_IN_DEBUG_AND_RELEASE OFF)
trinity_vendor_set(PROFILER_IN_DEBUG_AND_RELEASE OFF)
# The same scene steps the same on every platform and compiler, for networking in M11, at some cost in speed. Jolt is then built with precise floating point and no fused multiply-add
trinity_vendor_set(CROSS_PLATFORM_DETERMINISTIC ON)
# A body's object layer holds the collision layers of all its colliders as a mask, with a bit beside them for whether it moves, which takes more than Jolt's default 16 bits
trinity_vendor_set(OBJECT_LAYER_BITS 32)
foreach(option USE_AVX USE_AVX2 USE_LZCNT USE_TZCNT USE_F16C USE_FMADD)
    trinity_vendor_set(${option} ${TRINITY_PHYSICS_AVX2})
endforeach()
trinity_vendor_directory(JoltPhysics SUBDIRECTORY Build)

# Jolt asks every target that links it to be built for its instructions. Only Jolt and the engine's physics sources are, so everything else, the engine's CPU check included, runs on any x64 processor
get_target_property(_jolt_options Jolt INTERFACE_COMPILE_OPTIONS)
if(NOT _jolt_options)
    set(_jolt_options "")
endif()
# The engine's physics sources do their sums as Jolt does, so a shape cooked or a body placed there comes out the same everywhere too
list(APPEND _jolt_options "$<IF:$<CXX_COMPILER_ID:MSVC>,/fp:precise,-ffp-contract=off>")
trinity_vendor_set(TRINITY_PHYSICS_COMPILE_OPTIONS "${_jolt_options}")
set_property(TARGET Jolt PROPERTY INTERFACE_COMPILE_OPTIONS "")
list(APPEND TRINITY_VENDOR_TARGETS Jolt)

# Box2D 3.1
trinity_vendor_set(BOX2D_DISABLE_SIMD OFF)
trinity_vendor_set(BOX2D_AVX2 ${TRINITY_PHYSICS_AVX2})
trinity_vendor_directory(box2d)
list(APPEND TRINITY_VENDOR_TARGETS box2d)

# --- Fonts and UI -----------------------------------------------------------------------------

# FreeType
trinity_vendor_set(FT_DISABLE_ZLIB TRUE)
trinity_vendor_set(FT_DISABLE_BZIP2 TRUE)
trinity_vendor_set(FT_DISABLE_PNG TRUE)
trinity_vendor_set(FT_DISABLE_HARFBUZZ TRUE)
trinity_vendor_set(FT_DISABLE_BROTLI TRUE)
trinity_vendor_directory(freetype)
if(NOT TARGET Freetype::Freetype)
    add_library(Freetype::Freetype ALIAS freetype)
endif()
list(APPEND TRINITY_VENDOR_TARGETS freetype)

# Dear ImGui (docking branch)
trinity_vendor_require(imgui imgui.cpp)
add_library(imgui STATIC EXCLUDE_FROM_ALL
    imgui/imgui.cpp
    imgui/imgui_demo.cpp
    imgui/imgui_draw.cpp
    imgui/imgui_tables.cpp
    imgui/imgui_widgets.cpp
    imgui/misc/cpp/imgui_stdlib.cpp
    imgui/misc/freetype/imgui_freetype.cpp
)
add_library(imgui::imgui ALIAS imgui)
target_include_directories(imgui SYSTEM PUBLIC imgui)
target_compile_definitions(imgui PUBLIC IMGUI_ENABLE_FREETYPE IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
target_compile_features(imgui PUBLIC cxx_std_17)
target_link_libraries(imgui PRIVATE Freetype::Freetype)
list(APPEND TRINITY_VENDOR_TARGETS imgui)

# ImGuizmo - gizmos. Only its headers come from here: Forge compiles ImGuizmo.cpp itself against the engine's Dear ImGui, so the gizmos draw with Forge's one ImGui context. Its curve editor is compiled the same way for the Sound Event panel, and its sequencer, gradient and graph editors will be once a panel needs them
trinity_vendor_require(ImGuizmo src/ImGuizmo.cpp)
add_library(ImGuizmo INTERFACE)
add_library(ImGuizmo::ImGuizmo ALIAS ImGuizmo)
target_include_directories(ImGuizmo SYSTEM INTERFACE ImGuizmo/src)

# RmlUi - in-game UI. Finds FreeType through the target defined above.
trinity_vendor_set(RMLUI_SAMPLES OFF)
trinity_vendor_set(RMLUI_FONT_ENGINE "freetype")
trinity_vendor_set(CMAKE_DISABLE_FIND_PACKAGE_Freetype TRUE)   # never fall back to a system copy
trinity_vendor_directory(RmlUi)
# RmlUi's FreeType library is made and ended by the engine instead, through FreeType memory the engine counts under GameUI, as ImGui's is under UI. Only that one source is renamed, and it skips RmlUi's precompiled header, which is built without the names
set_source_files_properties(RmlUi/Source/Core/FontEngineDefault/FreeTypeInterface.cpp TARGET_DIRECTORY rmlui_core PROPERTIES
    COMPILE_DEFINITIONS "FT_Init_FreeType=TrinityRmlUi_InitFreeType;FT_Done_FreeType=TrinityRmlUi_DoneFreeType"
    SKIP_PRECOMPILE_HEADERS ON
)
list(APPEND TRINITY_VENDOR_TARGETS rmlui_core rmlui_debugger)

# --- Assets -----------------------------------------------------------------------------------

# stb - image decode for the importer (header-only; the implementation unit lives in the engine).
trinity_vendor_require(stb stb_image.h)
add_library(stb INTERFACE)
add_library(stb::stb ALIAS stb)
target_include_directories(stb SYSTEM INTERFACE stb)

# KTX-Software - KTX2 textures with Basis Universal. ktx_read reads and transcodes, and ktx also encodes and writes
trinity_vendor_set(KTX_GIT_VERSION_FULL v4.4.2)
trinity_vendor_set(KTX_FEATURE_TOOLS OFF)
trinity_vendor_set(KTX_FEATURE_TESTS OFF)
trinity_vendor_set(KTX_FEATURE_DOC OFF)
trinity_vendor_set(KTX_FEATURE_JNI OFF)
trinity_vendor_set(KTX_FEATURE_PY OFF)
trinity_vendor_set(KTX_FEATURE_GL_UPLOAD OFF)
trinity_vendor_set(KTX_FEATURE_VK_UPLOAD OFF)
trinity_vendor_set(KTX_FEATURE_LOADTEST_APPS OFF)
trinity_vendor_set(BASISU_SUPPORT_OPENCL OFF)
trinity_vendor_directory(KTX-Software)
list(APPEND TRINITY_VENDOR_TARGETS ktx ktx_read)

# zstd - compressing the files in packs. ktx and ktx_read both compile zstd 1.5.5 into themselves, so only its header comes from here, and the code from whichever of the two a target links
trinity_vendor_require(KTX-Software external/basisu/zstd/zstd.h)
add_library(zstd_headers INTERFACE)
add_library(zstd::headers ALIAS zstd_headers)
target_include_directories(zstd_headers SYSTEM INTERFACE KTX-Software/external/basisu/zstd)

# miniaudio - audio device, mixing and decoding. OGG Vorbis decodes through stb_vorbis from the stb submodule, which goes in around miniaudio's implementation as miniaudio's documentation lays out. stb_vorbis allocates with malloc, so its implementation calls three functions the engine defines instead, which count what it allocates under the Audio tag
trinity_vendor_require(miniaudio miniaudio.c)
trinity_vendor_require(stb stb_vorbis.c)
set(TRINITY_MINIAUDIO_UNIT "${CMAKE_CURRENT_BINARY_DIR}/MiniaudioUnit.c")
file(CONFIGURE OUTPUT "${TRINITY_MINIAUDIO_UNIT}" @ONLY CONTENT [=[
#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"
#include "miniaudio.c"
#undef STB_VORBIS_HEADER_ONLY

/* Every header stb_vorbis includes comes first, so their declarations of malloc and free are read before the names change */
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_MSC_VER) || defined(__MINGW32__)
#include <malloc.h>
#endif
#if defined(__linux__) || defined(__linux) || defined(__sun__) || defined(__EMSCRIPTEN__) || defined(__NEWLIB__)
#include <alloca.h>
#endif

void* TrinityAudioAllocate(size_t size);
void* TrinityAudioReallocate(void* memory, size_t size);
void TrinityAudioFree(void* memory);

#define malloc(size) TrinityAudioAllocate(size)
#define realloc(memory, size) TrinityAudioReallocate(memory, size)
#define free(memory) TrinityAudioFree(memory)
#include "stb_vorbis.c"
]=])
add_library(miniaudio STATIC EXCLUDE_FROM_ALL "${TRINITY_MINIAUDIO_UNIT}")
add_library(miniaudio::miniaudio ALIAS miniaudio)
target_include_directories(miniaudio SYSTEM PUBLIC miniaudio)
target_include_directories(miniaudio PRIVATE stb)
# Public, since they change miniaudio's structures. The engine loads clips on its own job system, so miniaudio's resource manager and its thread are left out, and an engine without a device mixes from the main thread, so the Null backend is too
target_compile_definitions(miniaudio PUBLIC MA_NO_RESOURCE_MANAGER MA_NO_NULL)
if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(miniaudio PUBLIC Threads::Threads ${CMAKE_DL_LIBS} m)
endif()
list(APPEND TRINITY_VENDOR_TARGETS miniaudio)

# simdjson + fastgltf - glTF 2.0
trinity_vendor_set(SIMDJSON_DEVELOPER_MODE OFF)
trinity_vendor_directory(simdjson)
if(NOT TARGET simdjson::simdjson)
    add_library(simdjson::simdjson ALIAS simdjson)
endif()
trinity_vendor_set(FASTGLTF_ENABLE_INSTALL OFF)
trinity_vendor_directory(fastgltf)
list(APPEND TRINITY_VENDOR_TARGETS simdjson fastgltf)

# meshoptimizer - vertex cache and vertex fetch ordering for imported meshes
trinity_vendor_set(MESHOPT_INSTALL OFF)
trinity_vendor_directory(meshoptimizer)
list(APPEND TRINITY_VENDOR_TARGETS meshoptimizer)

# assimp
trinity_vendor_set(ASSIMP_BUILD_TESTS OFF)
trinity_vendor_set(ASSIMP_BUILD_ASSIMP_TOOLS OFF)
trinity_vendor_set(ASSIMP_BUILD_SAMPLES OFF)
trinity_vendor_set(ASSIMP_BUILD_DOCS OFF)
trinity_vendor_set(ASSIMP_INSTALL OFF)
trinity_vendor_set(ASSIMP_NO_EXPORT ON)
trinity_vendor_set(ASSIMP_WARNINGS_AS_ERRORS OFF)
trinity_vendor_set(ASSIMP_INJECT_DEBUG_POSTFIX OFF)
trinity_vendor_set(ASSIMP_BUILD_USE_CCACHE OFF)
trinity_vendor_set(ASSIMP_BUILD_ZLIB ON)
trinity_vendor_set(ASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT OFF)
trinity_vendor_set(ASSIMP_BUILD_FBX_IMPORTER ON)
trinity_vendor_set(ASSIMP_BUILD_OBJ_IMPORTER ON)
trinity_vendor_set(ASSIMP_BUILD_COLLADA_IMPORTER ON)
trinity_vendor_directory(assimp)
list(APPEND TRINITY_VENDOR_TARGETS assimp)

# --- Graphics ---------------------------------------------------------------------------------

if(TRINITY_RHI_VULKAN)
    trinity_vendor_directory(Vulkan-Headers)

    # volk - function loader
    set(_volk_platform_define "")
    if(TRINITY_PLATFORM STREQUAL "Windows")
        set(_volk_platform_define VK_USE_PLATFORM_WIN32_KHR)
    elseif(TRINITY_PLATFORM STREQUAL "macOS")
        set(_volk_platform_define VK_USE_PLATFORM_METAL_EXT)
    endif()
    trinity_vendor_set(VOLK_PULL_IN_VULKAN OFF)
    trinity_vendor_set(VOLK_STATIC_DEFINES "${_volk_platform_define}")
    trinity_vendor_directory(volk)
    target_link_libraries(volk PUBLIC Vulkan::Headers)
    list(APPEND TRINITY_VENDOR_TARGETS volk)

    # VulkanMemoryAllocator
    trinity_vendor_set(VMA_ENABLE_INSTALL OFF)
    trinity_vendor_directory(VulkanMemoryAllocator)
endif()

if(TRINITY_RHI_D3D12)
    # DirectX-Headers
    trinity_vendor_set(DXHEADERS_BUILD_TEST OFF)
    trinity_vendor_set(DXHEADERS_BUILD_GOOGLE_TEST OFF)
    trinity_vendor_set(DXHEADERS_INSTALL OFF)
    trinity_vendor_directory(DirectX-Headers)

    # D3D12MemoryAllocator
    trinity_vendor_set(D3D12MA_BUILD_SAMPLE OFF)
    trinity_vendor_directory(D3D12MemoryAllocator)
    target_link_libraries(D3D12MemoryAllocator PUBLIC
        $<BUILD_INTERFACE:Microsoft::DirectX-Headers>
        $<BUILD_INTERFACE:Microsoft::DirectX-Guids>)
    target_compile_definitions(D3D12MemoryAllocator PUBLIC D3D12MA_USING_DIRECTX_HEADERS)
    list(APPEND TRINITY_VENDOR_TARGETS DirectX-Headers DirectX-Guids D3D12MemoryAllocator)
endif()

# --- XR ---------------------------------------------------------------------------------------

if(TRINITY_XR)
    # OpenXR-SDK - the loader and its headers. Nothing links the loader: the engine opens it by path
    trinity_vendor_set(DYNAMIC_LOADER ON)
    trinity_vendor_set(BUILD_WITH_SYSTEM_JSONCPP OFF)
    # One file name in every configuration, the one the engine opens
    trinity_vendor_set(OPENXR_DEBUG_POSTFIX "")
    trinity_vendor_directory(OpenXR-SDK)
    # The engine's C runtime, where the SDK picks the static one, and the folders the SDK renames
    set_target_properties(openxr_loader PROPERTIES MSVC_RUNTIME_LIBRARY "${CMAKE_MSVC_RUNTIME_LIBRARY}" FOLDER "Vendor")
    set_property(GLOBAL PROPERTY PREDEFINED_TARGETS_FOLDER "CMakePredefinedTargets")
    list(APPEND TRINITY_VENDOR_TARGETS openxr_loader)
endif()

# --- Aggregate --------------------------------------------------------------------------------

add_custom_target(Trinity-Vendor COMMENT "All third-party libraries built")
add_dependencies(Trinity-Vendor ${TRINITY_VENDOR_TARGETS})