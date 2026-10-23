cmake_minimum_required(VERSION 3.15)
project(CodexUsageTMPlugin LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# TrafficMonitor plugins are plain DLLs exporting TMPluginGetInstance.
add_library(CodexUsageTMPlugin SHARED
    src/CodexUsagePlugin.cpp
    src/CodexUsagePlugin.h
    src/CodexUsageParser.h
    src/CodexUsageCache.h
    include/PluginInterface.h
    include/mini_json.hpp
    res/icon.rc
    res/icon.ico
)

target_include_directories(CodexUsageTMPlugin PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# Plugin runs inside TrafficMonitor (a GUI app); no console subsystem needed.
set_target_properties(CodexUsageTMPlugin PROPERTIES
    PREFIX ""
    OUTPUT_NAME "CodexUsage"
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

if(MSVC)
    target_compile_options(CodexUsageTMPlugin PRIVATE
        /W3 /permissive- /utf-8 /EHsc
        /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX /DWIN32_LEAN_AND_MEAN
    )
    # Mark TMPluginGetInstance as the only exported symbol.
    target_link_options(CodexUsageTMPlugin PRIVATE
        /EXPORT:TMPluginGetInstance
    )
    # Embed the .ico as an icon resource so LoadIconW can find it.
    target_sources(CodexUsageTMPlugin PRIVATE res/icon.rc)
endif()

# Link the Windows libraries we actually use (CreateProcess, shell paths, etc.).
target_link_libraries(CodexUsageTMPlugin PRIVATE
    kernel32 user32 shell32
)

install(TARGETS CodexUsageTMPlugin RUNTIME DESTINATION plugins)

include(CTest)
if(BUILD_TESTING)
    add_executable(CodexUsageTests
        tests/CodexUsageTests.cpp
        src/CodexUsagePlugin.cpp
    )
    target_include_directories(CodexUsageTests PRIVATE include src)
    if(MSVC)
        target_compile_options(CodexUsageTests PRIVATE /W3 /permissive- /utf-8 /EHsc
            /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX /DWIN32_LEAN_AND_MEAN)
    endif()
    target_link_libraries(CodexUsageTests PRIVATE kernel32 user32 shell32)
    add_test(NAME CodexUsageCompatibility COMMAND CodexUsageTests)
endif()
