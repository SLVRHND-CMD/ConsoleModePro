cmake_minimum_required(VERSION 3.20)
project(ConsoleModeProNative LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Platform-independent frame pacing, swapchain policy & IPC protocol library (buildable & testable on Windows and Linux)
add_library(consolemode_pacer STATIC
    native/ConsoleModePro.Hook/src/frame_pacer.cpp
    native/ConsoleModePro.Hook/src/swapchain_policy.cpp
)
target_include_directories(consolemode_pacer PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/native/ConsoleModePro.Hook/include
)

if(WIN32)
    include(FetchContent)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        minhook
        GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
        GIT_TAG v1.3.4
    )
    FetchContent_MakeAvailable(minhook)

    add_library(ConsoleModeProHook SHARED
        native/ConsoleModePro.Hook/src/dllmain.cpp
        native/ConsoleModePro.Hook/src/ipc_client.cpp
        native/ConsoleModePro.Hook/src/dxgi_hook.cpp
    )
    set_target_properties(ConsoleModeProHook PROPERTIES
        OUTPUT_NAME "ConsoleModePro.Hook.x64"
        PREFIX ""
    )
    target_include_directories(ConsoleModeProHook PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/native/ConsoleModePro.Hook/include
        ${CMAKE_CURRENT_SOURCE_DIR}/native/ConsoleModePro.Hook/src
    )
    target_compile_definitions(ConsoleModeProHook PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        UNICODE
        _UNICODE
    )
    target_link_libraries(ConsoleModeProHook PRIVATE
        consolemode_pacer
        minhook
        dxgi
        d3d11
        d3d12
        winmm
        user32
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(frame_pacer_tests
        native/tests/frame_pacer_tests.cpp
    )
    target_link_libraries(frame_pacer_tests PRIVATE consolemode_pacer)
    add_test(NAME frame_pacer_tests COMMAND frame_pacer_tests)
endif()
