cmake_minimum_required(VERSION 3.25)
project(BorealCodecs LANGUAGES C)
include(FetchContent)

FetchContent_Declare(zstd
    URL https://codeload.github.com/facebook/zstd/tar.gz/refs/tags/v1.5.7
    URL_HASH SHA256=37D7284556B20954E56E1CA85B80226768902E2EDABD3B649E9E72C0C9012EE3
    SOURCE_DIR "${CMAKE_BINARY_DIR}/zstd"
    SOURCE_SUBDIR boreal-no-subproject)
FetchContent_Declare(lz4
    URL https://codeload.github.com/lz4/lz4/tar.gz/refs/tags/v1.10.0
    URL_HASH SHA256=537512904744B35E232912055CCF8EC66D768639FF3ABE5788D90D792EC5F48B
    SOURCE_DIR "${CMAKE_BINARY_DIR}/lz4"
    SOURCE_SUBDIR boreal-no-subproject)
FetchContent_MakeAvailable(zstd lz4)

file(GLOB sources "${zstd_SOURCE_DIR}/lib/common/*.c" "${zstd_SOURCE_DIR}/lib/compress/*.c" "${zstd_SOURCE_DIR}/lib/decompress/*.c")
add_library(boreal_codecs STATIC ${sources} "${lz4_SOURCE_DIR}/lib/lz4.c")
target_compile_definitions(boreal_codecs PRIVATE ZSTD_DISABLE_ASM _CRT_SECURE_NO_WARNINGS)
set_property(TARGET boreal_codecs PROPERTY MSVC_DEBUG_INFORMATION_FORMAT Embedded)
configure_file("${zstd_SOURCE_DIR}/LICENSE" "zstd-license.txt" COPYONLY)
configure_file("${lz4_SOURCE_DIR}/lib/LICENSE" "lz4-license.txt" COPYONLY)
