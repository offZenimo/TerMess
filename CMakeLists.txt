cmake_minimum_required(VERSION 3.21)
project(TerMess LANGUAGES CXX)

include(CTest)
if(BUILD_TESTING)
    add_executable(bluetooth-conversation-test tests/bluetooth_conversation_test.cpp)
    target_compile_features(bluetooth-conversation-test PRIVATE cxx_std_17)
    target_include_directories(bluetooth-conversation-test PRIVATE src)
    add_test(NAME bluetooth-conversation COMMAND bluetooth-conversation-test)
endif()

if(WIN32)
    add_executable(termess-client src/bluetooth_windows.cpp src/bluetooth_nearby.cpp)
    target_compile_features(termess-client PRIVATE cxx_std_17)
    target_link_libraries(termess-client PRIVATE ws2_32 bthprops)
    if(MSVC)
        set_property(TARGET termess-client PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
    option(TERMESS_BLUETOOTH_ONLY "Build only the standalone Bluetooth console client" OFF)
    if(TERMESS_BLUETOOTH_ONLY)
        return()
    endif()
endif()

find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Network LinguistTools Multimedia MultimediaWidgets)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)

if(MSVC)
    add_compile_options(/utf-8)
endif()

add_library(termess-desktop-ui STATIC
    desktop/appearance.cpp
    desktop/appearance.hpp
    desktop/attachment_transfer.cpp
    desktop/attachment_transfer.hpp
    desktop/chat_window.cpp
    desktop/chat_window_actions.cpp
    desktop/chat_window_profiles.cpp
    desktop/chat_window_lan.cpp
    desktop/chat_window.hpp
    desktop/conversation_widgets.cpp
    desktop/conversation_widgets.hpp
    desktop/local_room.cpp
    desktop/local_room.hpp
    desktop/media_preview.cpp
    desktop/media_preview.hpp
    desktop/voice_recorder.cpp
    desktop/voice_recorder.hpp
    desktop/server_connection.cpp
    desktop/server_connection.hpp
)
target_include_directories(termess-desktop-ui PUBLIC desktop PRIVATE src)
target_link_libraries(termess-desktop-ui PUBLIC Qt6::Widgets Qt6::Network Qt6::Multimedia Qt6::MultimediaWidgets)
# An embedded TLS listener lets desktop builds host a guest room without a separate server.
option(TERMESS_EMBEDDED_ROOM "Build the embedded desktop Wi-Fi host" ON)
if(TERMESS_EMBEDDED_ROOM)
    if(WIN32)
        set(OPENSSL_USE_STATIC_LIBS TRUE)
    endif()
    find_package(OpenSSL 3 QUIET COMPONENTS SSL Crypto)
    if(OpenSSL_FOUND)
        target_sources(termess-desktop-ui PRIVATE
            desktop/local_room_server.cpp desktop/local_room_server.hpp src/chat.cpp src/files.cpp)
        target_link_libraries(termess-desktop-ui PRIVATE OpenSSL::SSL OpenSSL::Crypto)
        target_compile_definitions(termess-desktop-ui PRIVATE TERMESS_EMBEDDED_ROOM)
        if(WIN32)
            target_compile_definitions(termess-desktop-ui PRIVATE NOMINMAX)
        endif()
    else()
        message(STATUS "OpenSSL 3 development libraries unavailable. Using the external Wi-Fi host helper.")
    endif()
endif()
qt_add_resources(termess-desktop-ui "termess_reactions"
    PREFIX "/fonts"
    BASE "desktop/fonts"
    FILES "desktop/fonts/TerMessReactions.ttf" "desktop/fonts/OFL.txt"
)
file(GLOB TERMESS_EMOJI_IMAGES CONFIGURE_DEPENDS "desktop/reactions/*.png")
qt_add_resources(termess-desktop-ui "termess_emoji"
    PREFIX "/reactions"
    BASE "desktop/reactions"
    FILES ${TERMESS_EMOJI_IMAGES} "desktop/reactions/NOTICE.txt" "desktop/reactions/LICENSE.txt"
)

if(WIN32 OR APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(termess-desktop-ui PRIVATE desktop/bluetooth_dialog.cpp desktop/bluetooth_dialog.hpp)
    target_compile_definitions(termess-desktop-ui PRIVATE TERMESS_DESKTOP_BLUETOOTH)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(termess-bluetooth src/bluetooth_main.cpp src/bluetooth.cpp src/bluetooth_nearby.cpp)
    find_path(TERMESS_BLUEZ_INCLUDE bluetooth/hci_lib.h)
    find_library(TERMESS_BLUEZ_LIBRARY bluetooth)
    if(TERMESS_BLUEZ_INCLUDE AND TERMESS_BLUEZ_LIBRARY)
        target_include_directories(termess-bluetooth PRIVATE "${TERMESS_BLUEZ_INCLUDE}")
        target_link_libraries(termess-bluetooth PRIVATE "${TERMESS_BLUEZ_LIBRARY}")
        target_compile_definitions(termess-bluetooth PRIVATE TERMESS_BLUEZ_DISCOVERY)
    endif()
endif()

qt_add_executable(termess-desktop desktop/main.cpp)
set_target_properties(termess-desktop PROPERTIES WIN32_EXECUTABLE ON MACOSX_BUNDLE ON)
target_link_libraries(termess-desktop PRIVATE termess-desktop-ui)
string(TIMESTAMP TERMESS_BUILD_VERSION "0.%d.%m.%H" UTC)
string(REGEX REPLACE "\\.0([0-9])" ".\\1" TERMESS_BUILD_VERSION "${TERMESS_BUILD_VERSION}")
target_compile_definitions(termess-desktop PRIVATE TERMESS_BUILD_VERSION="${TERMESS_BUILD_VERSION}")

qt_add_translations(termess-desktop
    TS_FILES desktop/termess_ru.ts
    RESOURCE_PREFIX "/i18n"
)

if(APPLE)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Bluetooth)
    target_sources(termess-desktop PRIVATE desktop/bluetooth_macos.cpp desktop/bluetooth_macos.hpp)
    target_include_directories(termess-desktop PRIVATE src)
    target_link_libraries(termess-desktop PRIVATE Qt6::Bluetooth)
    qt_import_plugins(termess-desktop INCLUDE Qt6::QDarwinBluetoothPermissionPlugin Qt6::QDarwinMicrophonePermissionPlugin)
    set_target_properties(termess-desktop PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/desktop/Info.plist.in")
endif()
if(WIN32)
    add_dependencies(termess-desktop termess-client)
elseif(TARGET termess-bluetooth)
    add_dependencies(termess-desktop termess-bluetooth)
endif()

if(BUILD_TESTING)
    find_package(Qt6 6.4 REQUIRED COMPONENTS Test)
    add_executable(termess-desktop-test tests/desktop_test.cpp)
    target_link_libraries(termess-desktop-test PRIVATE termess-desktop-ui Qt6::Test)
    if(TERMESS_EMBEDDED_ROOM AND OpenSSL_FOUND)
        target_compile_definitions(termess-desktop-test PRIVATE TERMESS_EMBEDDED_ROOM)
    endif()
    add_test(NAME desktop COMMAND termess-desktop-test)
    set_tests_properties(desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
endif()
