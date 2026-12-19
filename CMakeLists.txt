cmake_minimum_required(VERSION 3.30)
project(thread-sim VERSION 0.1.1 LANGUAGES CXX)

set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT ProgramDatabase)

option(THREAD_SIM_DEV "Build development-only test hooks" OFF)

if (NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
    message(FATAL_ERROR "thread-sim targets x64 Windows only, it reads the TSC and CPUID through x64 intrinsics.")
endif()

include(FetchContent)
FetchContent_Declare(win32ui
    GIT_REPOSITORY https://github.com/nohuto/win32-ui.git
    GIT_TAG 648ead69f5d86f243b286e81af58578a52119598
    EXCLUDE_FROM_ALL
)
FetchContent_MakeAvailable(win32ui)

win32ui_app_settings(thread_sim_compile_settings
    _WIN32_WINNT=0x0A00
    WINVER=0x0A00
    NTDDI_VERSION=0x0A00000C
    THREAD_SIM_VERSION_TEXT=L"${PROJECT_VERSION}"
    $<$<BOOL:${THREAD_SIM_DEV}>:THREAD_SIM_DEV=1>
)

include(cmake/ThreadSimTarget.cmake)
include(cmake/VerifyTargetGraph.cmake)

add_subdirectory(src)

add_executable(thread-sim WIN32
    src/app/main.cpp
    resources/app.rc
)
thread_sim_configure_executable(thread-sim)
target_compile_definitions(thread-sim PRIVATE
    THREAD_SIM_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    THREAD_SIM_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    THREAD_SIM_VERSION_PATCH=${PROJECT_VERSION_PATCH}
    THREAD_SIM_VERSION_STRING="${PROJECT_VERSION}"
)
target_include_directories(thread-sim PRIVATE "${PROJECT_SOURCE_DIR}/resources")
target_link_libraries(thread-sim PRIVATE thread_sim_frame)
target_link_options(thread-sim PRIVATE /MANIFEST:NO)
if (NOT CMAKE_CXX_FLAGS MATCHES "/fsanitize=address")
    target_link_options(thread-sim PRIVATE /DEPENDENTLOADFLAG:0x800)
endif()
set_property(TARGET thread-sim PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)

if (THREAD_SIM_DEV AND EXISTS "${PROJECT_SOURCE_DIR}/tests/unit/CMakeLists.txt")
    add_subdirectory(tests/unit)
endif()

thread_sim_verify_layers(
    "platform:"
    "engine:platform"
    "ui:platform"
    "frame:ui,engine,platform"
    "app:frame"
)
