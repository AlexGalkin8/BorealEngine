cmake_minimum_required(VERSION 3.25)
set(CMAKE_POLICY_DEFAULT_CMP0141 NEW)
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT Embedded)
project(BorealRmlUi LANGUAGES C CXX)

include(FetchContent)
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
set(BUILD_SHARED_LIBS OFF)
set(BUILD_TESTING OFF)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(FT_DISABLE_ZLIB ON)
set(FT_DISABLE_BZIP2 ON)
set(FT_DISABLE_PNG ON)
set(FT_DISABLE_HARFBUZZ ON)
set(FT_DISABLE_BROTLI ON)
set(DISABLE_FORCE_DEBUG_POSTFIX ON)
FetchContent_Declare(freetype
    URL https://codeload.github.com/freetype/freetype/tar.gz/refs/tags/VER-2-13-3
    URL_HASH SHA256=bc5c898e4756d373e0d991bab053036c5eb2aa7c0d5c67e8662ddc6da40c4103
    SOURCE_DIR "${CMAKE_BINARY_DIR}/freetype-VER-2-13-3"
)
block()
    # FreeType 2.13.3 still requests compatibility with CMake 3.5.
    set(CMAKE_POLICY_VERSION_MINIMUM 3.10)
    FetchContent_MakeAvailable(freetype)
endblock()
add_library(Freetype::Freetype ALIAS freetype)
set(CMAKE_DISABLE_FIND_PACKAGE_Freetype ON)

set(RMLUI_SAMPLES OFF)
set(RMLUI_PRECOMPILED_HEADERS OFF)
set(RMLUI_COMPILER_OPTIONS OFF)
FetchContent_Declare(rmlui
    URL https://codeload.github.com/mikke89/RmlUi/tar.gz/refs/tags/6.2
    URL_HASH SHA256=814c3ff7b9666280338d8f0dda85979f5daf028d01c85fc8975431d1e2fd8e8b
    SOURCE_DIR "${CMAKE_BINARY_DIR}/RmlUi-6.2"
)
FetchContent_MakeAvailable(rmlui)
