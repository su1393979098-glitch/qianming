# 独立工程（不依赖根目录那个 imgui/vcpkg 版本）
#   cmake -S . -B build -G "Visual Studio 17 2022" -A x64
#   cmake --build build --config Release
# 产物：bin/crsed-console.exe
cmake_minimum_required(VERSION 3.20)
project(crsed_console LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if (MSVC)
    add_compile_options(/utf-8 /EHsc /W3 /permissive-)
    add_compile_definitions(NDEBUG WIN32_LEAN_AND_MEAN _WINDOWS)
    # R3.lib 是 /MD 编的（.drectve: /DEFAULTLIB:"MSVCRT" + ucrtbase 导入），必须一致
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
endif()

add_executable(crsed-console WIN32
    main.cpp
    mem/phys_mem.cpp
    mem/gdrv.cpp
    mem/gdrv_blob.cpp
    mem/crsed_drv.cpp
    crs/ecs.cpp
    crs/instakill.cpp
    ui/panel.cpp
    imgui/imgui.cpp
    imgui/imgui_draw.cpp
    imgui/imgui_widgets.cpp
    imgui/imgui_tables.cpp
    imgui/backends/imgui_impl_win32.cpp
    imgui/backends/imgui_impl_dx11.cpp
)

target_include_directories(crsed-console PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui
)

target_link_libraries(crsed-console PRIVATE
    d3d11 dxgi advapi32
    ${CMAKE_CURRENT_SOURCE_DIR}/R3.lib
)

set_target_properties(crsed-console PROPERTIES
    OUTPUT_NAME "crsed-console"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_CURRENT_SOURCE_DIR}/bin/Release"
)
