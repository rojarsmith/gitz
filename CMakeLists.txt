cmake_minimum_required(VERSION 3.25)

project(gitz VERSION 1.0.0 LANGUAGES CXX)

# C++23: std::expected is used for error handling throughout.
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)  # for VS Code IntelliSense / clangd

option(GITZ_BUILD_TESTS "Build the unit tests" ON)
option(GITZ_ALLOW_32BIT "Allow a 32-bit build (gitz is 64-bit by default)" OFF)

# 64-bit by default: stop early if the compiler targets 32-bit.
if(CMAKE_SIZEOF_VOID_P EQUAL 4 AND NOT GITZ_ALLOW_32BIT)
    message(FATAL_ERROR
        "gitz is built as 64-bit by default, but this compiler targets 32-bit.\n"
        "Use an x64 toolchain: Visual Studio 'x64 Native Tools' / Developer PowerShell "
        "(or cmake -A x64), MSYS2 UCRT64 instead of MINGW32. "
        "To build 32-bit anyway, pass -DGITZ_ALLOW_32BIT=ON.")
endif()
math(EXPR GITZ_BITS "${CMAKE_SIZEOF_VOID_P} * 8")
message(STATUS "gitz: ${GITZ_BITS}-bit build for ${CMAKE_SYSTEM_NAME} (${CMAKE_SYSTEM_PROCESSOR})")
option(GITZ_SANITIZE "Build with AddressSanitizer + UBSan (GCC/Clang only)" OFF)

# ---------------------------------------------------------------- core lib --
add_library(gitz_core STATIC
    src/cli.cpp
    src/deploykey.cpp
    src/github.cpp
    src/http_common.cpp
    src/localrepos.cpp
    src/runner.cpp
    src/repolist.cpp
    src/utf8.cpp
    src/workspace.cpp
)
target_include_directories(gitz_core PUBLIC src)
# nlohmann/json 3.11.3 (MIT), vendored as a single header so no download is needed.
target_include_directories(gitz_core SYSTEM PUBLIC third_party)

if(MSVC)
    target_compile_options(gitz_core PUBLIC /W4 /permissive- /utf-8 /Zc:__cplusplus)
    target_compile_definitions(gitz_core PUBLIC _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(gitz_core PUBLIC -Wall -Wextra -Wpedantic)
endif()

if(GITZ_SANITIZE AND NOT MSVC)
    target_compile_options(gitz_core PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(gitz_core PUBLIC -fsanitize=address,undefined)
endif()

# gitz pull --jobs runs git in several threads.
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(gitz_core PUBLIC Threads::Threads)

# Platform HTTP and process backends.
if(WIN32)
    target_sources(gitz_core PRIVATE src/http_winhttp.cpp src/runner_win.cpp)
    target_link_libraries(gitz_core PUBLIC winhttp)
    target_compile_definitions(gitz_core PUBLIC NOMINMAX UNICODE _UNICODE)
    if(MINGW)
        # Ship a self-contained exe (no libstdc++/libgcc DLLs needed).
        target_link_options(gitz_core PUBLIC -static)
    endif()
else()
    find_package(CURL REQUIRED)
    target_sources(gitz_core PRIVATE src/http_curl.cpp src/runner_posix.cpp)
    target_link_libraries(gitz_core PUBLIC CURL::libcurl)
endif()

# -------------------------------------------------------------------- app --
add_executable(gitz src/main.cpp)
target_link_libraries(gitz PRIVATE gitz_core)

# Windows: embed the icon (resources/gitz.ico, made from docs/logo/gitz-logo.svg)
# and the version shown in the file's Properties.
if(WIN32)
    enable_language(RC)
    set(GITZ_ICON_FILE "${CMAKE_CURRENT_SOURCE_DIR}/resources/gitz.ico")
    configure_file(resources/gitz.rc.in "${CMAKE_CURRENT_BINARY_DIR}/gitz.rc" @ONLY)
    target_sources(gitz PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/gitz.rc")
endif()

# ------------------------------------------------------------------ tests --
if(GITZ_BUILD_TESTS)
    enable_testing()
    add_executable(gitz_tests tests/tests.cpp)
    target_link_libraries(gitz_tests PRIVATE gitz_core)
    add_test(NAME gitz_tests COMMAND gitz_tests)
endif()

# ---------------------------------------------------------------- install --
# gitz is licensed under Apache-2.0 (LICENSE, NOTICE). Layout of an installed gitz:
#   Windows:       bin\gitz.exe, docs\{README*.md,LICENSE,NOTICE}, docs\third-party\...
#   Linux / macOS: bin/gitz, share/doc/gitz/{README*.md,LICENSE,NOTICE}, share/doc/gitz/third-party/...
# A package (CPack, below) moves LICENSE and NOTICE up to its top folder.
# On Linux and macOS this matches /usr/local, so `cmake --install build`
# (with sudo) puts gitz in /usr/local/bin.
include(GNUInstallDirs)
if(WIN32)
    set(GITZ_INSTALL_DOCDIR docs)
else()
    set(GITZ_INSTALL_DOCDIR ${CMAKE_INSTALL_DOCDIR})
endif()
install(TARGETS gitz RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES README.md README.zh-TW.md LICENSE NOTICE DESTINATION ${GITZ_INSTALL_DOCDIR})
# nlohmann/json is compiled into gitz; its MIT license asks for the notice to
# travel with the program.
install(FILES third_party/nlohmann/LICENSE.MIT
        DESTINATION ${GITZ_INSTALL_DOCDIR}/third-party
        RENAME nlohmann-json-LICENSE.MIT)

# ---------------------------------------------------------------- package --
# `cpack -C Release` (from the build folder) makes
#   gitz-<version>-<platform>.zip     on Windows
#   gitz-<version>-<platform>.tar.gz  on Linux and macOS
# Each unpacks to one folder of the same name holding the layout above, with
# LICENSE and NOTICE at the top of that folder rather than under the docs.
# The release workflow sets CPACK_PACKAGE_FILE_NAME itself (-D) so the name
# carries the tag or branch it built.
if(WIN32)
    set(GITZ_PKG_OS windows)
elseif(APPLE)
    set(GITZ_PKG_OS macos)
else()
    string(TOLOWER "${CMAKE_SYSTEM_NAME}" GITZ_PKG_OS)
endif()
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
    set(GITZ_PKG_ARCH "${CMAKE_OSX_ARCHITECTURES}")
else()
    string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" GITZ_PKG_ARCH)
endif()
if(GITZ_PKG_ARCH MATCHES "^(x86_64|amd64|x64)$")
    set(GITZ_PKG_ARCH x64)
elseif(GITZ_PKG_ARCH MATCHES "^(aarch64|arm64)$")
    set(GITZ_PKG_ARCH arm64)
endif()

set(CPACK_PACKAGE_NAME gitz)
set(CPACK_PACKAGE_VENDOR "NEUHEX")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_FILE_NAME "gitz-${PROJECT_VERSION}-${GITZ_PKG_OS}-${GITZ_PKG_ARCH}")
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY ON)
set(CPACK_STRIP_FILES ON)
if(WIN32)
    set(CPACK_GENERATOR ZIP)
else()
    set(CPACK_GENERATOR TGZ)
endif()
set(CPACK_GITZ_DOCDIR "${GITZ_INSTALL_DOCDIR}")
set(CPACK_PRE_BUILD_SCRIPTS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/package-top-files.cmake")
include(CPack)
