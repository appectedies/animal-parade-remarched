cmake_minimum_required(VERSION 3.20)

include(FetchContent)

# GLAD GL loader: use the vendored copy when present, otherwise fetch the
# generator and produce the same GL 3.3 core loader (glad1 keeps the
# glad/glad.h + gladLoadGLLoader API this code uses). Either way the result is
# a `glad` target nwiiruntime links against.
set(NWII_VENDORED_GLAD "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/glad")
if(EXISTS "${NWII_VENDORED_GLAD}/src/glad.c")
    add_library(glad STATIC "${NWII_VENDORED_GLAD}/src/glad.c")
    target_include_directories(glad PUBLIC "${NWII_VENDORED_GLAD}/include")
else()
    message(STATUS "vendored GLAD not found - fetching Dav1dde/glad v0.1.36")
    set(GLAD_PROFILE "core" CACHE STRING "" FORCE)
    set(GLAD_API "gl=3.3" CACHE STRING "" FORCE)
    set(GLAD_GENERATOR "c" CACHE STRING "" FORCE)
    FetchContent_Declare(glad
        GIT_REPOSITORY https://github.com/Dav1dde/glad.git
        GIT_TAG        v0.1.36
    )
    # glad 0.1.36 asks for an old CMake: CMake 4 refuses that unless told the minimum policy
    if(NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM)
        set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
    endif()
    FetchContent_MakeAvailable(glad)
endif()

add_library(nwiiruntime STATIC
    src/core/loader.cpp
    src/core/config.cpp
    src/core/os_hle_stubs.cpp
    src/core/event_scheduler.cpp
    src/core/prof.cpp
    src/core/mods.cpp
    src/core/mod_models.cpp
    src/core/mod_settings.cpp
    src/core/script.cpp
    src/core/seed_mixes.cpp
    src/core/talk_rules.cpp
    src/core/user_settings.cpp
    src/core/controls.cpp
    src/ui/menus.cpp
    src/ui/window_icon.cpp
    src/input/input_manager.cpp
    src/input/sources/mouse_keyboard_source.cpp
    src/input/sources/gamepad_source.cpp
    src/input/sources/phone_source.cpp
    src/hle/memory.cpp
    src/hle/gx.cpp
    src/hle/pad.cpp
    src/hle/ap_kpad.cpp
    src/hle/ap_menumouse.cpp
    src/hle/ap_orbit.cpp
    src/hle/ap_holditem.cpp
    src/hle/ap_quickitems.cpp
    src/hle/ap_transitions.cpp
    src/hle/ap_prompts.cpp
    src/hle/ap_clothes.cpp
    src/hle/ap_looks.cpp
    src/hle/ax_dsp.cpp
    src/hle/thp_video.cpp
    src/hle/ap_widescreen.cpp
    src/hle/ap_gameinterp.cpp
    src/hle/ap_psmtx.cpp
    src/game/game.cpp
    src/game/mine.cpp
    src/game/appraisal.cpp
    src/game/selftest.cpp
    src/hle/dvd.cpp
    src/hle/gx/fifo_parser.cpp
    src/hle/gx/gx_matrix_seam.cpp
    src/hle/gx/gx_state_seam.cpp
    src/hle/gx/gx_state_seam.cpp
    src/hle/gx/stream_blend.cpp
    src/hle/gx/renderer_gl.cpp
    src/hle/gx/renderer_factory.cpp
    src/hle/gx/tev_shader_gen.cpp
    src/hle/texture_cache_gl.cpp
    src/hle/hires_textures.cpp
    src/hle/texture_names.cpp
    src/hle/ax.cpp
    src/hle/ios.cpp
    src/hle/ios_kernel.cpp
    src/hle/virtual_disc.cpp
    src/hw/mmio_dispatcher.cpp
    src/platform/platform.cpp
    src/platform/host.cpp
    src/platform/wii_platform.cpp
    src/platform/gc_platform.cpp
    src/hw/hw_pi.cpp
    src/hw/hw_pe.cpp
    src/hw/hw_vi.cpp
    src/hw/hw_dsp.cpp
    src/hw/hw_ai.cpp
    src/hw/hw_di.cpp
    src/hw/hw_ipc.cpp
    src/hw/hw_all.cpp
    src/hw/hw_cp.cpp
    src/hle/devices/di_device.cpp
    src/hle/devices/fs_device.cpp
    src/hle/devices/stm_device.cpp
    src/hle/devices/usb_device.cpp
    src/hle/devices/es_device.cpp
    src/hle/interpreter.cpp
)

target_link_libraries(nwiiruntime PUBLIC SDL2-static tomlplusplus::tomlplusplus glad)

# Replacement textures and loose mod files: PNG decoding (libspng), XXH64 texture names (xxHash,
# header-only) and JSON (mod.json, glTF; nlohmann/json, header-only, fetched when not installed)
# NWII_PORTABLE=ON: a binary for other Linux systems (a Steam Deck): the C++ runtime is linked in
# and libpng comes from source, so only glibc (as old as the build system's) and zlib are needed
option(NWII_PORTABLE "link the C++ runtime statically, for other Linux systems" OFF)
# (fetched and built in when the system lacks them - e.g. the Steam Runtime SDK used for Steam
# Deck builds)
find_path(NWII_SPNG_INCLUDE spng.h)
find_library(NWII_SPNG_LIB spng)
if(NOT NWII_SPNG_INCLUDE OR NOT NWII_SPNG_LIB OR NWII_PORTABLE)
    set(SPNG_SHARED OFF CACHE BOOL "" FORCE)
    set(SPNG_STATIC ON CACHE BOOL "" FORCE)
    set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(spng
        URL https://github.com/randy408/libspng/archive/refs/tags/v0.7.4.tar.gz
    )
    FetchContent_MakeAvailable(spng)
    set(NWII_SPNG_INCLUDE ${spng_SOURCE_DIR}/spng)
    set(NWII_SPNG_LIB spng_static)
endif()
find_path(NWII_XXHASH_INCLUDE xxhash.h)
if(NOT NWII_XXHASH_INCLUDE)
    FetchContent_Declare(xxhash
        URL https://github.com/Cyan4973/xxHash/archive/refs/tags/v0.8.2.tar.gz
        SOURCE_SUBDIR no-build
    )
    FetchContent_MakeAvailable(xxhash)
    set(NWII_XXHASH_INCLUDE ${xxhash_SOURCE_DIR})
endif()
find_package(nlohmann_json 3.11 QUIET)
if(NOT nlohmann_json_FOUND)
    FetchContent_Declare(nlohmann_json
        URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
    )
    FetchContent_MakeAvailable(nlohmann_json)
endif()
# BC7 encoder for the texture cache (bc7enc from bc7enc_rdo, MIT / public domain): only its
# encoder source is used, the project's own build is not
FetchContent_Declare(bc7enc
    URL https://github.com/richgel999/bc7enc_rdo/archive/b9438627eef73a1157e84201b6fa6eb2ffd6d9f0.tar.gz
    SOURCE_SUBDIR no-build
)
FetchContent_MakeAvailable(bc7enc)
target_sources(nwiiruntime PRIVATE ${bc7enc_SOURCE_DIR}/bc7enc.cpp ${bc7enc_SOURCE_DIR}/bc7decomp.cpp)  # (bc7decomp: an HD texture painted with the player's colours, looks.h)
set_source_files_properties(${bc7enc_SOURCE_DIR}/bc7enc.cpp PROPERTIES COMPILE_OPTIONS "-O3")
target_include_directories(nwiiruntime PRIVATE ${NWII_SPNG_INCLUDE} ${NWII_XXHASH_INCLUDE} ${bc7enc_SOURCE_DIR})
# bc7e, the same project's ISPC encoder (Apache 2.0): it uses every BC7 mode, including the
# ones with a separate alpha channel, so transparent edges keep their shape. Built with the ISPC
# compiler when there is one; NWII_BC7E_PREBUILT=<folder> takes objects made outside (the Steam
# Deck container has no ISPC: tools/build-deck.sh makes them first). Without either, bc7enc only.
find_program(NWII_ISPC ispc)
# (an ISPC on Linux makes Linux objects only: a Windows build made there uses bc7enc, unless given
# Windows objects through NWII_BC7E_PREBUILT)
if(WIN32 AND NOT CMAKE_HOST_WIN32)
    set(NWII_ISPC "")
endif()
set(NWII_BC7E_PREBUILT "" CACHE PATH "folder with bc7e objects and bc7e_ispc.h made by ispc")
set(NWII_BC7E_DIR "")
if(NWII_BC7E_PREBUILT)
    set(NWII_BC7E_DIR ${NWII_BC7E_PREBUILT})
elseif(NWII_ISPC)
    set(NWII_BC7E_DIR ${CMAKE_CURRENT_BINARY_DIR}/bc7e)
    file(MAKE_DIRECTORY ${NWII_BC7E_DIR})
    add_custom_command(
        OUTPUT ${NWII_BC7E_DIR}/bc7e.o ${NWII_BC7E_DIR}/bc7e_sse2.o ${NWII_BC7E_DIR}/bc7e_sse4.o
               ${NWII_BC7E_DIR}/bc7e_avx2.o ${NWII_BC7E_DIR}/bc7e_ispc.h
        COMMAND ${NWII_ISPC} -O2 ${bc7enc_SOURCE_DIR}/bc7e.ispc -o ${NWII_BC7E_DIR}/bc7e.o
                -h ${NWII_BC7E_DIR}/bc7e_ispc.h --target=sse2,sse4,avx2 --pic
                --opt=fast-math --opt=disable-assertions --quiet
        DEPENDS ${bc7enc_SOURCE_DIR}/bc7e.ispc
        COMMENT "Compiling bc7e.ispc")
endif()
if(NWII_BC7E_DIR)
    set(NWII_BC7E_OBJS ${NWII_BC7E_DIR}/bc7e.o ${NWII_BC7E_DIR}/bc7e_sse2.o
                       ${NWII_BC7E_DIR}/bc7e_sse4.o ${NWII_BC7E_DIR}/bc7e_avx2.o)
    set_source_files_properties(${NWII_BC7E_OBJS} PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
    set_source_files_properties(${NWII_BC7E_DIR}/bc7e_ispc.h PROPERTIES GENERATED TRUE)
    target_sources(nwiiruntime PRIVATE ${NWII_BC7E_OBJS} ${NWII_BC7E_DIR}/bc7e_ispc.h)
    target_include_directories(nwiiruntime PRIVATE ${NWII_BC7E_DIR})
    target_compile_definitions(nwiiruntime PRIVATE NWII_HAVE_BC7E=1)
    message(STATUS "Texture cache: bc7e (${NWII_BC7E_DIR})")
else()
    message(WARNING "No ISPC compiler: the texture cache uses bc7enc (rougher transparent edges)")
endif()

# Lua 5.4 for mods' scripts (src/core/script.cpp; MIT license), built from the release sources
FetchContent_Declare(lua
    URL https://www.lua.org/ftp/lua-5.4.7.tar.gz
    SOURCE_SUBDIR no-build
)
FetchContent_MakeAvailable(lua)
file(GLOB NWII_LUA_SOURCES ${lua_SOURCE_DIR}/src/*.c)
list(REMOVE_ITEM NWII_LUA_SOURCES ${lua_SOURCE_DIR}/src/lua.c ${lua_SOURCE_DIR}/src/luac.c)
add_library(nwii_lua STATIC ${NWII_LUA_SOURCES})
target_include_directories(nwii_lua PUBLIC ${lua_SOURCE_DIR}/src)
if(UNIX)
    target_compile_definitions(nwii_lua PRIVATE LUA_USE_POSIX)
endif()
target_link_libraries(nwiiruntime PRIVATE nwii_lua)
if(WIN32)
    # host.cpp: known folders (shell32, ole32 for CoTaskMemFree); the phone controller's sockets
    # (ws2_32). main() is the program's own (SDL_MAIN_HANDLED: no SDL2main).
    target_link_libraries(nwiiruntime PUBLIC shell32 ole32 ws2_32 dwmapi)
    target_compile_definitions(nwiiruntime PUBLIC SDL_MAIN_HANDLED)
endif()
# Dear ImGui (MIT license) for the game's own menus (src/ui/), with its SDL2 and OpenGL 3 backends
# (its own name: nWiiStudio fetches a different imgui as "imgui", and the first declaration of a
# name wins, so sharing it would hand one of them the wrong version)
FetchContent_Declare(nwii_imgui_src
    URL https://github.com/ocornut/imgui/archive/refs/tags/v1.91.8.tar.gz
    SOURCE_SUBDIR no-build
)
FetchContent_MakeAvailable(nwii_imgui_src)
add_library(nwii_imgui STATIC
    ${nwii_imgui_src_SOURCE_DIR}/imgui.cpp ${nwii_imgui_src_SOURCE_DIR}/imgui_draw.cpp ${nwii_imgui_src_SOURCE_DIR}/imgui_tables.cpp
    ${nwii_imgui_src_SOURCE_DIR}/imgui_widgets.cpp ${nwii_imgui_src_SOURCE_DIR}/backends/imgui_impl_sdl2.cpp
    ${nwii_imgui_src_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
target_include_directories(nwii_imgui PUBLIC ${nwii_imgui_src_SOURCE_DIR} ${nwii_imgui_src_SOURCE_DIR}/backends)
target_link_libraries(nwii_imgui PUBLIC SDL2-static)
target_link_libraries(nwiiruntime PRIVATE nwii_imgui)
# (PRIVATE: the translated game code must not see new compile flags - that would rebuild all of it)
target_link_libraries(nwiiruntime PRIVATE ${NWII_SPNG_LIB} nlohmann_json::nlohmann_json)
if(NWII_PORTABLE)
    target_link_options(nwiiruntime PUBLIC -static-libstdc++ -static-libgcc)
endif()
# NWII_TCMALLOC=ON: link tcmalloc (gperftools) in place of glibc's malloc. The GPU command
# parser and renderer allocate per command; glibc's malloc cost ~11% of the parser's time per
# draw (~5% of the renderer's) in Harmonica Town. Off by default: it crashed in its free list
# (2026-11-01; an AddressSanitizer run of the runtime found no memory errors, so most likely
# memory from another allocator - the GL driver's libraries - freed through it).
option(NWII_TCMALLOC "Link tcmalloc in place of glibc's malloc (crashed with the NVIDIA driver)" OFF)
set(NWII_NO_TCMALLOC ON)
if(NWII_TCMALLOC)
    set(NWII_NO_TCMALLOC OFF)
endif()
# NWII_ASAN=ON: the runtime built with AddressSanitizer (memory error hunts; implies glibc malloc)
option(NWII_ASAN "Build the runtime with AddressSanitizer" OFF)
if(NWII_ASAN)
    target_compile_options(nwiiruntime PRIVATE -fsanitize=address -fno-omit-frame-pointer)
    target_link_options(nwiiruntime PUBLIC -fsanitize=address)
    set(NWII_NO_TCMALLOC ON)
endif()
if(NOT NWII_NO_TCMALLOC)
    find_library(NWII_TCMALLOC_LIB NAMES tcmalloc_minimal)
endif()
if(NWII_TCMALLOC_LIB AND NOT NWII_NO_TCMALLOC)
    message(STATUS "nWiiRuntime: using tcmalloc (${NWII_TCMALLOC_LIB})")
    target_link_libraries(nwiiruntime PUBLIC -Wl,--no-as-needed ${NWII_TCMALLOC_LIB} -Wl,--as-needed)
endif()

if(APPLE)
    find_library(COCOA_LIBRARY Cocoa)
    find_library(METAL_LIBRARY Metal)
    find_library(QUARTZCORE_LIBRARY QuartzCore)
    find_library(IOKIT_LIBRARY IOKit)
    find_library(COREVIDEO_LIBRARY CoreVideo)
    target_link_libraries(nwiiruntime PUBLIC 
        ${COCOA_LIBRARY} 
        ${METAL_LIBRARY} 
        ${QUARTZCORE_LIBRARY}
        ${IOKIT_LIBRARY} 
        ${COREVIDEO_LIBRARY}
    )
    target_sources(nwiiruntime PRIVATE src/hle/gx/renderer_metal.mm)
endif()

target_include_directories(nwiiruntime PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

# add_executable(nwiiruntime_exe src/main.cpp)
# target_link_libraries(nwiiruntime_exe PRIVATE nwiiruntime)

# target_link_libraries(nwiiruntime_exe PRIVATE nwiirecomp_lib)
