cmake_minimum_required(VERSION 3.20)
project(skvirt LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Quick Qml DBus Widgets Concurrent Multimedia)
find_package(LayerShellQt REQUIRED)
find_package(KF6Config REQUIRED)
find_package(KF6CoreAddons REQUIRED)
find_package(KF6I18n REQUIRED)
find_package(KF6KCMUtils REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(HUNSPELL REQUIRED IMPORTED_TARGET hunspell)
find_package(LibIMECore REQUIRED)
find_package(LibIMEPinyin REQUIRED)

# Vosk (vosk-api): the speech recognition library voice input is decoded with.
# No CMake config file ships with it, so locate the header and library by hand.
find_path(VOSK_INCLUDE_DIR vosk_api.h)
find_library(VOSK_LIBRARY vosk)
if(NOT VOSK_INCLUDE_DIR OR NOT VOSK_LIBRARY)
    message(FATAL_ERROR
        "vosk-api not found — install the vosk-api package, or point "
        "VOSK_INCLUDE_DIR/VOSK_LIBRARY at it")
endif()

qt6_add_executable(skvirt
    src/main.cpp
    src/KeyboardWindow.cpp
    src/KeyboardController.cpp
    src/UinputKeyboard.cpp
    src/InputMonitor.cpp
    src/KWinVk.cpp
    src/FcitxIm.cpp
    src/LayoutGenerator.cpp
    src/SettingsBridge.cpp
    src/SuggestionEngine.cpp
    src/VoiceInput.cpp
)

target_include_directories(skvirt PRIVATE src ${CMAKE_CURRENT_BINARY_DIR}
    ${VOSK_INCLUDE_DIR})

# libime/fcitx5 headers need C++20 (std::span, deduced function templates);
# the rest of the codebase is C++17-clean and compiles fine as C++20.
set_target_properties(skvirt PROPERTIES CXX_STANDARD 20)

kconfig_add_kcfg_files(skvirt GENERATE_MOC src/skvirt.kcfgc)

qt6_add_resources(skvirt "qml"
    PREFIX "/skvirt"
    FILES
        src/qml/main.qml
        src/qml/SkvirtKeyboard.qml
        src/qml/Key.qml
        src/qml/MacTheme.qml
)

target_link_libraries(skvirt PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Quick
    Qt6::Qml
    Qt6::DBus
    Qt6::Widgets
    Qt6::Concurrent
    Qt6::Multimedia
    LayerShellQt::Interface
    KF6::ConfigCore
    KF6::ConfigGui
    KF6::CoreAddons
    KF6::I18n
    PkgConfig::HUNSPELL
    LibIME::Core
    LibIME::Pinyin
    ${VOSK_LIBRARY}
)

add_subdirectory(kcm)
