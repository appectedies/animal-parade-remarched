# The prebuilt kit: the runtime and its libraries, built without any game code. Mirrors the top of
# the project nwiirecomp writes for a game (nWiiRecomp/src/recompiler.cpp), plus a stand-in for the
# game's program whose compile flags and link line tools/kit/collect.py records for tools/setup.py.
cmake_minimum_required(VERSION 3.20)
project(NWiiKit LANGUAGES C CXX)

set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(NWII_RUNTIME "" CACHE PATH "NWiiRecomp/nWiiRuntime")
if(NOT EXISTS "${NWII_RUNTIME}/CMakeLists.txt")
    message(FATAL_ERROR "set -DNWII_RUNTIME to NWiiRecomp/nWiiRuntime")
endif()
set(NWII_PORTABLE ON CACHE BOOL "" FORCE)

include(FetchContent)
FetchContent_Declare(
    tomlplusplus
    GIT_REPOSITORY https://github.com/marzer/tomlplusplus.git
    GIT_TAG        v3.4.0
)
FetchContent_MakeAvailable(tomlplusplus)

FetchContent_Declare(
    SDL2
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG        release-2.28.5
)
set(SDL2_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
# (SDL resamples audio itself: libsamplerate would be one more library the player needs)
set(SDL_LIBSAMPLERATE OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(SDL2)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    foreach(_sdl_target SDL2 SDL2-static)
        if(TARGET ${_sdl_target})
            target_compile_options(${_sdl_target} PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wno-error=incompatible-pointer-types>)
        endif()
    endforeach()
endif()

# zlib (for libspng) built in, so the game needs nothing from the system but glibc: its 15 C files
# as a library of our own (zlib's CMake setup can't be exported with libspng's). libspng asks
# find_package(ZLIB) for ZLIB::ZLIB: that becomes this library.
FetchContent_Declare(zlib
    URL https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
    SOURCE_SUBDIR no-cmake
)
FetchContent_MakeAvailable(zlib)
set(_z ${zlib_SOURCE_DIR})
add_library(kit_zlib STATIC ${_z}/adler32.c ${_z}/compress.c ${_z}/crc32.c ${_z}/deflate.c ${_z}/gzclose.c
    ${_z}/gzlib.c ${_z}/gzread.c ${_z}/gzwrite.c ${_z}/inflate.c ${_z}/infback.c ${_z}/inftrees.c
    ${_z}/inffast.c ${_z}/trees.c ${_z}/uncompr.c ${_z}/zutil.c)
target_include_directories(kit_zlib PUBLIC $<BUILD_INTERFACE:${_z}>)
target_compile_definitions(kit_zlib PRIVATE HAVE_UNISTD_H HAVE_STDARG_H)
add_library(ZLIB::ZLIB ALIAS kit_zlib)
set(ZLIB_INCLUDE_DIR ${_z} CACHE PATH "" FORCE)
set(ZLIB_LIBRARY kit_zlib CACHE STRING "" FORCE)

add_subdirectory(${NWII_RUNTIME} nWiiRuntime)
# (libspng exports its targets for installing; its zlib must be in that export set too, though
# nothing here is ever installed)
install(TARGETS kit_zlib EXPORT SPNGTargets ARCHIVE DESTINATION lib)

# the recompiler and its analyser link the runtime: tools/make-release.sh builds the nwiirecomp
# target here, with the same compiler and libraries (not part of the kit itself)
add_subdirectory(${NWII_RUNTIME}/../nWiiAnalyzer nWiiAnalyzer)
add_subdirectory(${NWII_RUNTIME}/../nWiiRecomp nWiiRecomp)

# the game's program without the game: same sources from the runtime, same settings
# (divti3.c: glibc's memcpy, fma... in the game rather than Zig's; its object goes in the kit with main's)
add_executable(AnimalParade ${NWII_RUNTIME}/src/core/main.cpp divti3.c)
target_include_directories(AnimalParade PRIVATE ${NWII_RUNTIME}/src ${NWII_RUNTIME}/include)
target_link_libraries(AnimalParade PRIVATE nwiiruntime)
if(WIN32)
    # a window, no console (the launcher keeps the output in logs/last-run.log), and the manifest
    # (game.rc -> game.res, given to the link as it is: collect.py puts it in the kit's obj/)
    set(_res ${CMAKE_CURRENT_BINARY_DIR}/game.res)
    add_custom_command(OUTPUT ${_res}
        COMMAND ${CMAKE_RC_COMPILER} /fo ${_res} ${CMAKE_CURRENT_SOURCE_DIR}/game.rc
        DEPENDS game.rc game.manifest WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    add_custom_target(game_res DEPENDS ${_res})
    add_dependencies(AnimalParade game_res)
    target_link_options(AnimalParade PRIVATE -Wl,--subsystem,windows ${_res})
endif()
