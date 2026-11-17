cmake_minimum_required(VERSION 3.21)
project(TerMess LANGUAGES CXX)

find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Network)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)

qt_add_executable(termess-desktop
    desktop/main.cpp
    desktop/chat_window.cpp
    desktop/chat_window.hpp
    desktop/server_connection.cpp
    desktop/server_connection.hpp
)
set_target_properties(termess-desktop PROPERTIES WIN32_EXECUTABLE ON MACOSX_BUNDLE ON)
target_include_directories(termess-desktop PRIVATE src)
target_link_libraries(termess-desktop PRIVATE Qt6::Widgets Qt6::Network)
