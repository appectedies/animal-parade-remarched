cmake_minimum_required(VERSION 3.21)
project(nWiiStudio)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)

# 1. Raylib
FetchContent_Declare(
    raylib
    GIT_REPOSITORY https://github.com/raysan5/raylib.git
    GIT_TAG        3b12ba162bf58289fd2536604b6c805c128b0813   # pinned (master moves; this commit builds together)
)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(raylib)

# 2. ImGui
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        d682dc41f58b98c9343ffbaa7d94f07e9024b3ca   # pinned (docking moves; this commit builds together)
)
FetchContent_MakeAvailable(imgui)

# 3. rlImGui
FetchContent_Declare(
    rlImGui
    GIT_REPOSITORY https://github.com/raylib-extras/rlImGui.git
    GIT_TAG        1550009359ad975927f7f0e4a3f47e3f27123ea9   # pinned (main moves; this commit builds together)
)
FetchContent_MakeAvailable(rlImGui)

# 4. TextEditor
FetchContent_Declare(
    imgui_colortextedit
    GIT_REPOSITORY https://github.com/BalazsJako/ImGuiColorTextEdit.git
    GIT_TAG        ca2f9f1462e3b60e56351bc466acda448c5ea50d   # pinned (master moves; this commit builds together)
)
FetchContent_MakeAvailable(imgui_colortextedit)

# 5. MemoryEditor
FetchContent_Declare(
    imgui_club
    GIT_REPOSITORY https://github.com/ocornut/imgui_club.git
    GIT_TAG        b083116866e05e0d4bccb2c7f28d94a76ee4965e   # pinned (main moves; this commit builds together)
)
FetchContent_MakeAvailable(imgui_club)

# 6. FileDialog
FetchContent_Declare(
    imgui_file_dialog
    GIT_REPOSITORY https://github.com/aiekick/ImGuiFileDialog.git
    GIT_TAG        d0e97b2adc3d3452d72c750c7305dc0291acd052   # pinned (master moves; this commit builds together)
)
FetchContent_GetProperties(imgui_file_dialog)
if(NOT imgui_file_dialog_POPULATED)
    FetchContent_Populate(imgui_file_dialog)
endif()

# Build ImGui
add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp
)
target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR})

# Build rlImGui
add_library(rlimgui STATIC
    ${rlimgui_SOURCE_DIR}/rlImGui.cpp
)
target_include_directories(rlimgui PUBLIC ${rlimgui_SOURCE_DIR} ${imgui_SOURCE_DIR})
target_link_libraries(rlimgui PUBLIC raylib imgui)

# Build TextEditor
add_library(imgui_colortextedit_lib STATIC
    ${imgui_colortextedit_SOURCE_DIR}/TextEditor.cpp
)
target_include_directories(imgui_colortextedit_lib PUBLIC ${imgui_colortextedit_SOURCE_DIR})
target_link_libraries(imgui_colortextedit_lib PUBLIC imgui)

# Build MemoryEditor
add_library(imgui_memory_editor_lib INTERFACE)
target_include_directories(imgui_memory_editor_lib INTERFACE
    ${imgui_club_SOURCE_DIR}/imgui_memory_editor
)
target_link_libraries(imgui_memory_editor_lib INTERFACE imgui)

# Build FileDialog
add_library(imgui_filedialog_lib STATIC
    ${imgui_file_dialog_SOURCE_DIR}/ImGuiFileDialog.cpp
)
target_include_directories(imgui_filedialog_lib PUBLIC 
    ${imgui_file_dialog_SOURCE_DIR}
    ${imgui_SOURCE_DIR}
)
target_link_libraries(imgui_filedialog_lib PUBLIC imgui)

file(GLOB_RECURSE STUDIO_SOURCES "src/*.cpp")
file(GLOB_RECURSE STUDIO_HEADERS "include/*.hpp")

add_executable(nWiiStudio ${STUDIO_SOURCES} ${STUDIO_HEADERS})

target_include_directories(nWiiStudio PRIVATE 
    include
    ${CMAKE_CURRENT_SOURCE_DIR}/../nWiiAnalyzer/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../nWiiRecomp/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../nWiiRuntime/include
)

target_link_libraries(nWiiStudio PRIVATE
    raylib
    imgui
    rlimgui
    imgui_colortextedit_lib
    imgui_memory_editor_lib
    imgui_filedialog_lib
    nwiirecomp_lib
    nwiianalyzer
    nwiiruntime
)

if (WIN32)
    target_link_libraries(nWiiStudio PRIVATE winmm)
endif()
