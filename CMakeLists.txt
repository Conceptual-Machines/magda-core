cmake_minimum_required(VERSION 3.24)

# macOS: support back to Big Sur (first Apple Silicon release)
if(APPLE AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS version")
endif()

# Naming the SDK puts -isysroot into compile_commands.json. Apple's /usr/bin/c++
# finds the SDK through xcrun and so records nothing, which leaves Homebrew's
# clang-tidy unable to find <vector>. Tools that read the database cannot compute
# the path themselves, so it has to be written down here.
# Empty rather than undefined is the normal state here: CMake declares the cache
# entry and leaves it blank when the compiler resolves the SDK by itself, so a
# plain NOT DEFINED guard never fires and a non-FORCE set() cannot fill it in.
# Only fills a blank value, so an explicitly chosen SDK still wins.
if(APPLE AND NOT CMAKE_OSX_SYSROOT)
    set(CMAKE_OSX_SYSROOT "macosx" CACHE STRING "macOS SDK for the compile database" FORCE)
endif()

# Windows has no system libxml2 (see vcpkg.json); it comes from vcpkg, which CI
# wires in via -DCMAKE_TOOLCHAIN_FILE. For local dev (CLion, plain cmake, the
# Makefile) auto-detect a vcpkg install from the VCPKG_ROOT environment variable
# so find_package(LibXml2) resolves without anyone passing the toolchain by hand.
# Must run before project(); an explicit -DCMAKE_TOOLCHAIN_FILE still wins, and
# on macOS/Linux (system libxml2, no VCPKG_ROOT) this is a no-op.
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE AND DEFINED ENV{VCPKG_ROOT})
    set(_magda_vcpkg_toolchain "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake")
    if(EXISTS "${_magda_vcpkg_toolchain}")
        set(CMAKE_TOOLCHAIN_FILE "${_magda_vcpkg_toolchain}"
            CACHE STRING "Vcpkg toolchain file")
    endif()
    unset(_magda_vcpkg_toolchain)
endif()

# Derive the version dynamically instead of hardcoding it. Prefer an explicit
# -DMAGDA_FULL_VERSION (set by release CI); otherwise read it from git tags
# (e.g. "0.12.0-rc2" or "0.12.0-rc2-15-g1391223"). This runs before project() so
# the numeric component can feed project(VERSION ...). MAGDA_FALLBACK_VERSION
# covers builds with no git history or tags (e.g. a source tarball).
set(MAGDA_FALLBACK_VERSION "0.1.0")
if(NOT DEFINED MAGDA_FULL_VERSION OR MAGDA_FULL_VERSION STREQUAL "")
    execute_process(
        COMMAND git describe --tags --always
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        OUTPUT_VARIABLE MAGDA_GIT_VERSION
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE GIT_DESCRIBE_RESULT
    )
    if(GIT_DESCRIBE_RESULT EQUAL 0 AND MAGDA_GIT_VERSION MATCHES "^v?(.+)$")
        set(MAGDA_FULL_VERSION "${CMAKE_MATCH_1}")
    else()
        set(MAGDA_FULL_VERSION "${MAGDA_FALLBACK_VERSION}")
    endif()
endif()

# Numeric dotted version for project() and the executable metadata (macOS
# CFBundleShortVersionString / CFBundleVersion, Windows VERSIONINFO). These
# require a plain X.Y.Z, so strip any pre-release / git-describe suffix from
# MAGDA_FULL_VERSION (e.g. "0.12.0-rc2-15-g1391223" -> "0.12.0"). Falls back when
# there is no leading numeric component (e.g. a bare commit hash from --always).
if(MAGDA_FULL_VERSION MATCHES "^v?([0-9]+(\\.[0-9]+)+)")
    set(MAGDA_BUNDLE_VERSION "${CMAKE_MATCH_1}")
else()
    set(MAGDA_BUNDLE_VERSION "${MAGDA_FALLBACK_VERSION}")
endif()

project(Magda VERSION ${MAGDA_BUNDLE_VERSION} LANGUAGES C CXX)

# ccache when installed. A configure that names its own launcher, even an empty one, keeps it.
find_program(CCACHE_PROGRAM ccache)
if(CCACHE_PROGRAM)
    foreach(lang C CXX)
        if(NOT DEFINED CMAKE_${lang}_COMPILER_LAUNCHER)
            set(CMAKE_${lang}_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
        endif()
    endforeach()
endif()

# GNU ld takes up to 5 GiB on a debug link, and a cached build reaches every link at once: allow
# one per 6 GiB of memory. Only Ninja has pools; a configure that names its own link pool keeps it.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT DEFINED CMAKE_JOB_POOL_LINK)
    cmake_host_system_information(RESULT _magda_memory_mib QUERY TOTAL_PHYSICAL_MEMORY)
    math(EXPR _magda_link_jobs "${_magda_memory_mib} / 6144")
    if(_magda_link_jobs LESS 1)
        set(_magda_link_jobs 1)
    endif()
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS magda_link=${_magda_link_jobs})
    set(CMAKE_JOB_POOL_LINK magda_link)
    unset(_magda_memory_mib)
    unset(_magda_link_jobs)
endif()

# Set C++ standard (milestone 28: the declarative lane needs ranges::to)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# JUCE options
option(JUCE_BUILD_EXTRAS "Build JUCE Examples" OFF)
option(JUCE_BUILD_EXAMPLES "Build JUCE Extras" OFF)
set(MAGDA_EXTENSION_DIRS "" CACHE STRING
    "Extension directories to build into the app, ;-separated, relative to the source root")
include(cmake/MagdaExtensions.cmake)

# Build type
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# Compiler flags
if(MSVC)
    # Debug uses /Z7 (debug info embedded in each .obj) rather than /Zi (a
    # separate, shared compile-time PDB). /Z7 has no shared PDB, so:
    #   - parallel cl.exe workers never contend on a PDB (no /FS needed), and
    #   - the .obj is self-contained, which is what makes ccache able to cache
    #     MSVC Debug builds. /Zi can't be cached (the PDB write is a side effect
    #     ccache can't replay) - that's what broke the earlier sccache attempt.
    # Release gets its shipped PDB from the linker (/Z7 + /DEBUG, magda/daw/CMakeLists.txt).
    # Override BOTH languages: C dependencies built via FetchContent (lua) still
    # default to /Zi, which reintroduces the shared compile-time PDB this switch
    # exists to remove. ccache can't replay the PDB side effect, so /Zi C objects
    # race on mspdbsrv under -j and fail with "C1090 PDB API call failed".
    set(CMAKE_C_FLAGS_DEBUG "/Z7 /Od /W3")
    set(CMAKE_CXX_FLAGS_DEBUG "/Z7 /Od /W3")
    set(CMAKE_CXX_FLAGS_RELEASE "/O2 /DNDEBUG")
    # NOMINMAX: stop <windows.h> defining min()/max() macros, which clobber
    # std::min/std::max. The Faust poly instruments (poly-dsp.h) transitively
    # pull in <windows.h>, so without this they fail to compile on MSVC.
    add_compile_definitions(NOMINMAX)
    # /OPT:REF,ICF preserve release dead-stripping; /Z7 + /DEBUG applied per-target (see magda/daw/CMakeLists.txt)
    string(APPEND CMAKE_EXE_LINKER_FLAGS_RELEASE " /OPT:REF /OPT:ICF")
else()
    set(CMAKE_CXX_FLAGS_DEBUG "-g -O0 -Wall -Wextra")
    set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG")
endif()

# Options
option(MAGDA_BUILD_TESTS "Build tests" ON)
option(MAGDA_BUILD_EXAMPLES "Build developer example tools (e.g. lua_smoke REPL)" OFF)
option(MAGDA_BUILD_FAUST_VEC_BENCH "Build the Faust scalar-vs-vector codegen benchmark" OFF)
option(MAGDA_ALLOW_MULTIPLE_INSTANCES "Let every launch run as its own instance (testing only, #3658)" OFF)

# JUCE_LOG_ASSERTIONS changes juce::ListenerList's layout, and so juce::ValueTree's. magda_daw
# sets it for tests; outside Debug, where JUCE does not, every target in the tree has to agree.
if(MAGDA_BUILD_TESTS)
    add_compile_definitions($<$<NOT:$<CONFIG:Debug>>:JUCE_LOG_ASSERTIONS=1>)
endif()

# CLAP semantic-search backend (ONNX Runtime). Forced off on Intel macOS because
# upstream ORT dropped osx-x86_64 prebuilts in 1.26. The rest of the media DB
# (catalogue, indexing, metadata search) still works without it.
set(_magda_clap_default ON)
if(APPLE)
    # ORT 1.26 only ships single-arch binaries, so any build that targets
    # x86_64 (Intel-only or arm64+x86_64 universal) must disable CLAP.
    if(CMAKE_OSX_ARCHITECTURES)
        if(CMAKE_OSX_ARCHITECTURES MATCHES "x86_64|i386")
            set(_magda_clap_default OFF)
        endif()
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|i386")
        set(_magda_clap_default OFF)
    endif()
endif()
option(MAGDA_HAVE_CLAP "Enable CLAP audio/text encoders via ONNX Runtime" ${_magda_clap_default})

# Find packages
find_package(Threads REQUIRED)
find_package(LibXml2 REQUIRED)

# Include FetchContent for dependency management
include(FetchContent)

# Set policies for compatibility
if (POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

# Set policy for minimum version compatibility
if (POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()

# Allow lower cmake version for dependencies
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)

# JSON handling - using JUCE's built-in JSON support instead of nlohmann/json
# FetchContent_Declare(
#     nlohmann_json
#     GIT_REPOSITORY https://github.com/nlohmann/json.git
#     GIT_TAG v3.11.3
# )

# gRPC removed - using simple in-process agent system instead

# Hide host symbols by default so hosted plugins with their own static JUCE copy
# cannot bind to MAGDA's JUCE definitions at load time.
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

# JUCE is the explicit framework dependency for the app and native host.
# 9.0.5 clones a memory font's face on every lookup, asserting on fonts without axes (#3387).
include(cmake/SubmodulePatches.cmake)
magda_apply_submodule_patch(${CMAKE_CURRENT_SOURCE_DIR}/third_party/JUCE
                            ${CMAKE_CURRENT_SOURCE_DIR}/patches/juce-memory-font-no-clone.patch)
# 9.0.6 drains one shared LV2 Worker response queue from every instance's render thread (#3462).
magda_apply_submodule_patch(${CMAKE_CURRENT_SOURCE_DIR}/third_party/JUCE
                            ${CMAKE_CURRENT_SOURCE_DIR}/patches/juce-lv2-instance-worker-responses.patch)
add_subdirectory(third_party/JUCE)

# ARA SDK 2.3.0, the release JUCE 9 requires (its BREAKING_CHANGES.md) (#1579). Headers only.
juce_set_ara_sdk_path(${CMAKE_CURRENT_SOURCE_DIR}/third_party/ara_sdk)

# SoundTouch — time stretching for the native engine (#1882, #2037). Vendored here
# rather than borrowed from the Tracktion fork, which the engine may not include.
# Signalsmith Stretch sits beside it and is header-only, so it needs no target.
add_subdirectory(third_party/soundtouch)

# Ableton Link 4.1.1 (#929). Its AbletonLinkConfig.cmake sets CMAKE_CXX_STANDARD 17 in the
# includer's scope, so the function it wraps is called directly.
include(third_party/link/cmake_include/ConfigureAbletonLink.cmake)
ConfigureAbletonLink(${CMAKE_CURRENT_SOURCE_DIR}/third_party/link)

# magda-sdk: the JUCE-free core shared with other hosts (#2239).
add_subdirectory(third_party/magda-sdk)
add_subdirectory(magda/devices)

# LLM API client module (juce_core only)
juce_add_module(${CMAKE_CURRENT_SOURCE_DIR}/third_party/juce-llm/juce_llm)

# llama.cpp — embedded local inference. OFF builds a stub whose model loads fail,
# so the llama.cpp submodule need not be initialised (#3235).
option(MAGDA_LOCAL_LLM "Build embedded local inference (llama.cpp)" ON)
set(MAGDA_LLM_VULKAN "AUTO" CACHE STRING
    "llama.cpp Vulkan backend on Windows and Linux: AUTO (when the SDK is found), ON or OFF")
set_property(CACHE MAGDA_LLM_VULKAN PROPERTY STRINGS AUTO ON OFF)
if(MAGDA_LOCAL_LLM)
    set(LLAMA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(LLAMA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(LLAMA_BUILD_SERVER OFF CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    if(APPLE)
        set(GGML_METAL ON CACHE BOOL "" FORCE)
        set(GGML_METAL_EMBED_LIBRARY ON CACHE BOOL "" FORCE)
        # Baseline SSE4.2 + AVX instead of -march=native, which tunes to the build machine:
        # on an Intel Mac cross-build it resolves to the Apple host.
        if(CMAKE_OSX_ARCHITECTURES MATCHES "x86_64"
           OR (NOT CMAKE_OSX_ARCHITECTURES AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64"))
            set(GGML_NATIVE OFF CACHE BOOL "" FORCE)
            set(GGML_AVX2   OFF CACHE BOOL "" FORCE)
            set(GGML_FMA    OFF CACHE BOOL "" FORCE)
            set(GGML_F16C   OFF CACHE BOOL "" FORCE)
            set(GGML_BMI2   OFF CACHE BOOL "" FORCE)
        endif()
    else()
        # Backends load at run time: the CPU backend picks the variant this CPU
        # supports, and a machine without a Vulkan loader skips the GPU instead of failing to start.
        set(GGML_METAL OFF CACHE BOOL "" FORCE)
        set(GGML_NATIVE OFF CACHE BOOL "" FORCE)
        set(GGML_BACKEND_DL ON CACHE BOOL "" FORCE)
        set(GGML_CPU_ALL_VARIANTS ON CACHE BOOL "" FORCE)
        set(BUILD_SHARED_LIBS ON)

        set(MAGDA_LLM_VULKAN_FOUND OFF)
        if(NOT MAGDA_LLM_VULKAN STREQUAL "OFF")
            find_package(Vulkan COMPONENTS glslc QUIET)
            # vcpkg's find_package wrapper re-parses its arguments, so a backslash path breaks it.
            string(REPLACE "\\" "/" MAGDA_VULKAN_SDK "$ENV{VULKAN_SDK}")
            find_package(SPIRV-Headers CONFIG QUIET HINTS "${MAGDA_VULKAN_SDK}")
            if(Vulkan_FOUND AND Vulkan_glslc_FOUND AND SPIRV-Headers_FOUND)
                set(MAGDA_LLM_VULKAN_FOUND ON)
            elseif(MAGDA_LLM_VULKAN STREQUAL "ON")
                message(FATAL_ERROR "MAGDA_LLM_VULKAN=ON needs the Vulkan SDK (loader, glslc, SPIRV-Headers)")
            else()
                message(WARNING "Vulkan SDK not found: local models run on the CPU only")
            endif()
        endif()
        set(GGML_VULKAN ${MAGDA_LLM_VULKAN_FOUND} CACHE BOOL "" FORCE)

        # llama.cpp writes its libraries and backend modules here unconditionally; copied next to the app.
        set(MAGDA_LLAMA_RUNTIME_DIR "${CMAKE_BINARY_DIR}/bin")
    endif()
    # Vendored llama.cpp is a C++17 codebase and pins no standard of its own, so it
    # inherits this project's. It does not compile at ours: C++23 clang rejects its
    # explicit specialisations after instantiation, and MSVC its char8_t use. Build
    # it at the standard it targets.
    set(MAGDA_CXX_STANDARD ${CMAKE_CXX_STANDARD})
    set(CMAKE_CXX_STANDARD 17)
    add_subdirectory(third_party/llama.cpp)
    # Local speech to text. whisper.cpp builds against llama.cpp's ggml target
    # rather than its own, so its pin must keep ggml/include in step with llama.cpp's.
    set(WHISPER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(WHISPER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(WHISPER_BUILD_SERVER OFF CACHE BOOL "" FORCE)
    set(WHISPER_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
    add_subdirectory(third_party/whisper.cpp EXCLUDE_FROM_ALL)
    set(CMAKE_CXX_STANDARD ${MAGDA_CXX_STANDARD})
    unset(BUILD_SHARED_LIBS)

    if(MSVC AND TARGET llama)
        # Vendored llama.cpp leans on implicit numeric conversions (size_t->int,
        # double->float, etc.), so MSVC emits ~750 benign C4244/C4267/C4305
        # warnings from src/ and src/models/. Not our code, not actionable, and the
        # diagnostic volume slows the build; silence them on the llama target.
        # C4101 = unreferenced local variable (also upstream, also benign).
        target_compile_options(llama PRIVATE /wd4244 /wd4267 /wd4305 /wd4101)
    endif()
endif()

include(magda/daw/audio/DevicesDependencies.cmake)

# Catch2 for testing
if(MAGDA_BUILD_TESTS)
    FetchContent_Declare(
        Catch2
        GIT_REPOSITORY https://github.com/catchorg/Catch2.git
        GIT_TAG v3.4.0
    )
endif()

# No external dependencies needed for simple agent system

if(MAGDA_BUILD_TESTS)
    FetchContent_MakeAvailable(Catch2)
endif()

# Lua 5.4 — embedded scripting runtime (issue #29).
# Lua's official source distribution ships no CMakeLists.txt, so
# FetchContent_MakeAvailable just populates lua_SOURCE_DIR; the actual
# static library is built by magda/scripting/CMakeLists.txt.
#
# Three URLs for one file, tried in order: our magda-deps copy, then lua.org and
# Debian's pool. www.lua.org is a single small host that has gone unreachable from
# the self-hosted runners and from private networks; every source carries the
# pristine upstream tarball, and the hash proves it before anything is unpacked.
FetchContent_Declare(
    lua
    URL https://github.com/Conceptual-Machines/magda-deps/releases/download/lua-5.4.7/lua-5.4.7.tar.gz
        https://www.lua.org/ftp/lua-5.4.7.tar.gz
        http://deb.debian.org/debian/pool/main/l/lua5.4/lua5.4_5.4.7.orig.tar.gz
    URL_HASH SHA256=9fbf5e28ef86c69858f6d3d34eccc32e911c1a28b4120ff3e84aaa70cfbf1e30
)
FetchContent_MakeAvailable(lua)

# SQLite 3.53.1 — embedded media DB engine (issue #768).
# Like Lua, the official amalgamation ships no CMakeLists, so FetchContent
# just populates sqlite3_SOURCE_DIR and the static library is built by
# third_party/sqlite/CMakeLists.txt with FTS5 and foreign keys enabled.
# www.sqlite.org is a single host like www.lua.org, so our magda-deps copy goes first (#1386).
FetchContent_Declare(
    sqlite3
    URL https://github.com/Conceptual-Machines/magda-deps/releases/download/sqlite-3.53.1/sqlite-amalgamation-3530100.zip
        https://www.sqlite.org/2026/sqlite-amalgamation-3530100.zip
    URL_HASH SHA3_256=3c07136e4f6b5dd0c395be86455014039597bc65b6851f7111e88f71b6e06114
)
FetchContent_MakeAvailable(sqlite3)
add_subdirectory(third_party/sqlite)

# LAME 3.100 — MP3 encoder for export (#2955, #3032). No CMake upstream, so the
# static library is built by third_party/lame/CMakeLists.txt. SourceForge is the
# project's own host; Debian's pool carries the same tarball, as for Lua above.
FetchContent_Declare(
    lame
    URL https://downloads.sourceforge.net/project/lame/lame/3.100/lame-3.100.tar.gz
        http://deb.debian.org/debian/pool/main/l/lame/lame_3.100.orig.tar.gz
    URL_HASH SHA256=ddfe36cab873794038ae2c1210557ad34857a4b6bdc515785d1da9e175b1da1e
)
FetchContent_MakeAvailable(lame)
add_subdirectory(third_party/lame)

# ONNX Runtime 1.26.0 — CLAP inference engine for the media DB (issue #768).
# Microsoft's NuGet package, which carries every platform's prebuilt library: the GitHub
# repo and its release archives went offline on 2026-11-17. The macOS library in it is
# byte-identical to the release archive's. Our magda-deps copy is tried first, NuGet second.
# Skipped on Intel macOS (MAGDA_HAVE_CLAP=OFF) since upstream dropped
# osx-x86_64 in 1.26 — those builds ship without semantic search.
if(MAGDA_HAVE_CLAP)
    set(ORT_VERSION 1.26.0)
    set(ORT_PACKAGE microsoft.ml.onnxruntime.${ORT_VERSION}.nupkg)
    FetchContent_Declare(
        onnxruntime
        URL           "https://github.com/Conceptual-Machines/magda-deps/releases/download/onnxruntime-${ORT_VERSION}/${ORT_PACKAGE}"
                      "https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/${ORT_VERSION}/${ORT_PACKAGE}"
        URL_HASH      SHA256=50cc3772668f04b8373ad65a36793f94699bc4e818f6e691fc68f1578c38ce42
        # A .nupkg is a zip; the name tells FetchContent to unpack it.
        DOWNLOAD_NAME onnxruntime-${ORT_VERSION}.zip
    )
    FetchContent_MakeAvailable(onnxruntime)
    add_subdirectory(third_party/onnxruntime)
endif()

# cpp-httplib 0.52.0 — HTTP/WebSocket transport for the remote API (issue #1856).
# Header-only on purpose: HTTPLIB_COMPILE splits the header with a Python script,
# and the adapter includes it from a single TU behind a pimpl, so there is
# nothing to gain for a new build prerequisite.
#
# OPENSSL, ZLIB, BROTLI and ZSTD all default to "use it if you find it", which
# would make the build depend on whatever happens to be installed on the machine.
# Forced off so every platform compiles the same thing; the remote API binds
# loopback only, so there is no TLS to configure.
set(HTTPLIB_COMPILE                  OFF CACHE BOOL "" FORCE)
set(HTTPLIB_INSTALL                  OFF CACHE BOOL "" FORCE)
set(HTTPLIB_TEST                     OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_OPENSSL_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_ZLIB_IF_AVAILABLE    OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_BROTLI_IF_AVAILABLE  OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_ZSTD_IF_AVAILABLE    OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    cpp-httplib
    GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git
    GIT_TAG v0.52.0
    PATCH_COMMAND ${CMAKE_COMMAND}
                  -DHTTPLIB_SOURCE_DIR=<SOURCE_DIR>
                  -DHTTPLIB_PATCH=${CMAKE_CURRENT_SOURCE_DIR}/patches/cpp-httplib-websocket-shutdown.patch
                  -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/patch_cpp_httplib.cmake
)
FetchContent_MakeAvailable(cpp-httplib)

# cpp-httplib is configured by macros read inside a header-only library, so a
# #define in one .cpp changes the inline functions that translation unit sees and
# nothing else. Two TUs in one executable disagreeing about a limit is an ODR
# violation whose winner is chosen by the linker, so the values live here, once,
# on the target every consumer already links.
#
# The payload cap governs how much of a frame is read into memory before any
# handler sees it. The read timeout is a liveness backstop; the small local patch
# above adds WebSocket::shutdown(), which wakes a blocked reader promptly without
# running a second framed read on the stopping thread.
target_compile_definitions(httplib INTERFACE
    CPPHTTPLIB_WEBSOCKET_MAX_PAYLOAD_LENGTH=262144
    CPPHTTPLIB_WEBSOCKET_READ_TIMEOUT_SECOND=3
)

# Simple agent system - no external dependencies needed

# Product-based subdirectories
# Before magda/daw: the app stages this binary into its bundle in a POST_BUILD
# step, so the target has to exist by the time that directory is processed. The
# bridge depends on nothing here in return — juce_core and cpp-httplib only.
add_subdirectory(magda/mcp_bridge)
add_subdirectory(magda/daw)
add_subdirectory(magda/scripting)
add_subdirectory(magda/agents)

# Native audio engine — isolated from magda/daw on purpose, so it is added
# after the model layer it compiles and links nothing else from it.
add_subdirectory(magda/engine)

magda_add_extension_dirs()

# Examples
if(MAGDA_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

# Tests
if(MAGDA_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()


# Writes the base-pack parameter manifests (#2939); built on request.
add_subdirectory(tools/device_manifests)

# Faust scalar-vs-vector codegen benchmark (#1397). Dispatch-only; it doubles
# the Faust generation work, so it stays out of ordinary builds.
if(MAGDA_BUILD_FAUST_VEC_BENCH)
    add_subdirectory(tools/faust_vec_bench)
endif()



# Install rules
install(TARGETS magda_daw_app
    BUNDLE DESTINATION .
    RUNTIME DESTINATION bin
)
if(NOT APPLE)
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/lang"
        DESTINATION bin
    )
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/resources/controllers"
        DESTINATION bin
    )
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/resources/models"
        DESTINATION bin
    )
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/third_party/dawproject"
        DESTINATION bin
    )
endif()
