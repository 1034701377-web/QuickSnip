cmake_minimum_required(VERSION 3.20)
project(QuickSnip LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(QUICKSNIP_STATIC_CRT "Link MSVC static runtime (/MT) for standalone Release binaries" OFF)
if(MSVC AND QUICKSNIP_STATIC_CRT)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

if(MSVC)
    add_compile_options(
        "$<$<COMPILE_LANGUAGE:CXX>:/utf-8;/W4;/EHsc;/bigobj>"
        "$<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:/GL;/Gy;/Gw>"
    )
    add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
endif()

set(QUICKSNIP_HOT_SOURCES
    src/common/gdi_utils.cpp
    src/capture/screen_capture.cpp
    src/capture/window_detector.cpp
    src/capture/scroll_capture.cpp
    src/editor/annotations.cpp
)

set(QUICKSNIP_COLD_UI_SOURCES
    src/editor/toolbar.cpp
    src/editor/overlay_window.cpp
    src/features/pin_window.cpp
    src/features/ocr_engine.cpp
    src/app/settings_dialog.cpp
    src/app/tray_app.cpp
)

if(MSVC)
    set_source_files_properties(${QUICKSNIP_HOT_SOURCES} src/main.cpp tests/test_core.cpp PROPERTIES
        COMPILE_OPTIONS "$<$<CONFIG:Release>:/O2>"
    )
    set_source_files_properties(${QUICKSNIP_COLD_UI_SOURCES} PROPERTIES
        COMPILE_OPTIONS "$<$<CONFIG:Release>:/O1>"
    )
endif()

set(QUICKSNIP_CORE_SOURCES
    ${QUICKSNIP_HOT_SOURCES}
    ${QUICKSNIP_COLD_UI_SOURCES}
)

add_library(quicksnip_core STATIC ${QUICKSNIP_CORE_SOURCES})
target_include_directories(quicksnip_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(quicksnip_core PUBLIC
    user32
    gdi32
    gdiplus
    dwmapi
    shell32
    comdlg32
    comctl32
    ole32
    shlwapi
    imm32
    windowsapp
)

add_executable(QuickSnip WIN32
    src/main.cpp
    src/resources/app.rc
    src/resources/app.manifest
)
target_link_libraries(QuickSnip PRIVATE quicksnip_core)

if(MSVC)
    target_link_libraries(QuickSnip PRIVATE delayimp)
    target_link_options(QuickSnip PRIVATE
        "$<$<CONFIG:Release>:/LTCG;/OPT:REF;/OPT:ICF>"
        /DELAYLOAD:gdiplus.dll
        /DELAYLOAD:dwmapi.dll
        /DELAYLOAD:COMDLG32.dll
        /DELAYLOAD:COMCTL32.dll
        /DELAYLOAD:ole32.dll
        /DELAYLOAD:OLEAUT32.dll
        /DELAYLOAD:shlwapi.dll
        /DELAYLOAD:imm32.dll
        /IGNORE:4199
    )
endif()

enable_testing()
add_executable(quicksnip_tests
    tests/test_core.cpp
)
target_link_libraries(quicksnip_tests PRIVATE quicksnip_core)
if(MSVC)
    target_link_options(quicksnip_tests PRIVATE
        "$<$<CONFIG:Release>:/LTCG;/OPT:REF;/OPT:ICF>"
    )
endif()
add_test(NAME QuickSnipCoreTests COMMAND quicksnip_tests)
