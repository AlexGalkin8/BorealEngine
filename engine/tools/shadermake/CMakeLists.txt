cmake_minimum_required(VERSION 3.30)
project(BorealShaderTools LANGUAGES C CXX)

include(FetchContent)
set(SHADERMAKE_FIND_COMPILERS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(shadermake
    GIT_REPOSITORY https://github.com/NVIDIA-RTX/ShaderMake.git
    GIT_TAG d7550f0fc69e724461eafbb0462467f2bec1b708
    GIT_SUBMODULES "")
FetchContent_MakeAvailable(shadermake)

set(render "${CMAKE_CURRENT_SOURCE_DIR}/../../source/render/source")
set(shaders "${CMAKE_CURRENT_SOURCE_DIR}/../../shaders")
add_executable(BorealPermutations main.cpp "${render}/shaderpermutation.cpp")
target_include_directories(BorealPermutations PRIVATE "${render}")
target_compile_features(BorealPermutations PRIVATE cxx_std_20)

if(NOT EXISTS "${BOREAL_DXC}")
    message(FATAL_ERROR "Set BOREAL_DXC to the Windows SDK x64 dxc.exe")
endif()

# Rebuild the complete set to detect newly shadowed includes.
add_custom_target(CookShaders
    COMMAND BorealPermutations config "${shaders}"
    COMMAND ShaderMake -p DXIL -b --flatten --sourceDir "${shaders}" -I "${shaders}"
        -c "${CMAKE_CURRENT_BINARY_DIR}/permutations.cfg" -o "${CMAKE_CURRENT_BINARY_DIR}/dxil"
        --compiler "${BOREAL_DXC}" --hlsl2021 -O 3 --stripReflection --force
    COMMAND BorealPermutations pack
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different cooked.tmp cookedpermutations.hpp
    DEPENDS ShaderMake BorealPermutations
    VERBATIM)
