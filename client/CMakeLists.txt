cmake_minimum_required(VERSION 3.16)

project(KChromecast
    VERSION 0.1.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Qt6 6.8 REQUIRED COMPONENTS
    Quick
    QuickControls2
    Multimedia
    Network
    QmlIntegration
)
find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
    libavcodec
    libavformat
    libavutil
    libswresample
    libswscale
)
pkg_check_modules(PULSE REQUIRED IMPORTED_TARGET libpulse)

qt_standard_project_setup(REQUIRES 6.8)

qt_add_executable(kchromecast
    src/main.cpp
    src/TvStreamClient.cpp
    src/EncoderPipeline.cpp
    src/SystemAudioCapture.cpp
)

qt_add_resources(kchromecast "kchromecast_icons"
    PREFIX "/kchromecast"
    FILES
        icons/kchromecast.png
)

set_source_files_properties(KChromecast/TypeScale.qml PROPERTIES
    QT_QML_SINGLETON_TYPE TRUE
)

qt_add_qml_module(kchromecast
    URI KChromecast
    QML_FILES
        KChromecast/Main.qml
        KChromecast/CastPage.qml
        KChromecast/TypeScale.qml
    SOURCES
        src/CasterController.h
        src/CasterController.cpp
)

target_include_directories(kchromecast PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

target_link_libraries(kchromecast
    PRIVATE
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::Multimedia
        Qt6::Network
        Qt6::QmlIntegration
        PkgConfig::FFMPEG
        PkgConfig::PULSE
)

target_compile_options(kchromecast PRIVATE -Wall -Wextra)
