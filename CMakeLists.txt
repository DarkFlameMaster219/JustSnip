cmake_minimum_required(VERSION 3.20)
cmake_policy(SET CMP0091 NEW)
project(JustSnip VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Common Windows definitions
add_compile_definitions(
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
    NTDDI_VERSION=0x0A000000
)

if(MSVC)
    add_compile_options(/utf-8 /EHsc /W3 /permissive-)
    add_compile_options($<$<CONFIG:Release>:/O2> $<$<CONFIG:Release>:/GL>)
    add_link_options($<$<CONFIG:Release>:/LTCG> $<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF>)
endif()

# Core pure-logic library (shared with unit tests)
add_library(JustSnipCore STATIC
    src/annotation/AnnotationTypes.h
    src/annotation/AnnotationManager.h
    src/annotation/AnnotationManager.cpp
    src/annotation/AnnotationRenderer.h
    src/annotation/AnnotationRenderer.cpp
    src/capture/ScreenCapture.h
    src/capture/ScreenCapture.cpp
    src/capture/WindowDetector.h
    src/capture/WindowDetector.cpp
    src/export/ImageExporter.h
    src/export/ImageExporter.cpp
    src/scroll/ImageStitcher.h
    src/scroll/ImageStitcher.cpp
    src/ocr/OcrTextNormalizer.h
    src/ocr/OcrTextNormalizer.cpp
)

target_include_directories(JustSnipCore PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(JustSnipCore PUBLIC
    user32
    gdi32
    d2d1
    dwrite
    windowscodecs
    dwmapi
    ole32
    oleaut32
    shell32
    comdlg32
    shlwapi
)

# Main Windows GUI Application
add_executable(JustSnip WIN32
    src/main.cpp
    src/resource.h
    src/app/Config.h
    src/app/Config.cpp
    src/app/TrayApp.h
    src/app/TrayApp.cpp
    src/app/SettingsDialog.h
    src/app/SettingsDialog.cpp
    src/overlay/ToolbarView.h
    src/overlay/ToolbarView.cpp
    src/overlay/CaptureOverlay.h
    src/overlay/CaptureOverlay.cpp
    src/scroll/ScrollCaptureSession.h
    src/scroll/ScrollCaptureSession.cpp
    src/ocr/NativeOcr.h
    src/ocr/NativeOcr.cpp
    src/ocr/OcrResultDialog.h
    src/ocr/OcrResultDialog.cpp
    resources/JustSnip.rc
)

target_link_libraries(JustSnip PRIVATE
    JustSnipCore
    advapi32
    comctl32
    imm32
    shcore
    windowsapp
)

# Avoid manifest duplication when embedding app.manifest directly
if(MSVC)
    set_target_properties(JustSnip PROPERTIES
        LINK_FLAGS "/MANIFEST:NO"
    )
endif()

# Unit Tests
enable_testing()
add_executable(JustSnipTests
    tests/test_main.cpp
)
target_link_libraries(JustSnipTests PRIVATE JustSnipCore)
add_test(NAME JustSnipUnitTests COMMAND JustSnipTests)
