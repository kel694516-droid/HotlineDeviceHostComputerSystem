cmake_minimum_required(VERSION 3.16)

project(PID_Control VERSION 0.1 LANGUAGES CXX)

# 针对 MinGW/GCC 编译器开启大目标文件支持，解决 QCustomPlot 编译报错
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wa,-mbig-obj)
endif()

set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Widgets)
find_package(Qt6 REQUIRED COMPONENTS Widgets SerialPort PrintSupport Gui GuiPrivate)

set(PROJECT_SOURCES
        main.cpp
        mainwindow.cpp
        mainwindow.h
        mainwindow.ui
        qcustomplot.cpp
        qcustomplot.h
)

if(${QT_VERSION_MAJOR} GREATER_EQUAL 6)
    include_directories(${CMAKE_CURRENT_SOURCE_DIR})
    # 引入 QXlsx 模块
    add_subdirectory(QXlsx)

    qt_add_executable(PID_Control
        MANUAL_FINALIZATION
        ${PROJECT_SOURCES}
    )
else()
    if(ANDROID)
        add_library(PID_Control SHARED
            ${PROJECT_SOURCES}
        )
    else()
        add_executable(PID_Control
            ${PROJECT_SOURCES}
        )
    endif()
endif()

target_link_libraries(PID_Control PRIVATE Qt6::Widgets Qt6::SerialPort Qt6::PrintSupport QXlsx::QXlsx)

if(${QT_VERSION} VERSION_LESS 6.1.0)
  set(BUNDLE_ID_OPTION MACOSX_BUNDLE_GUI_IDENTIFIER com.example.PID_Control)
endif()
set_target_properties(PID_Control PROPERTIES
    ${BUNDLE_ID_OPTION}
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
    MACOSX_BUNDLE TRUE
    WIN32_EXECUTABLE TRUE
)

include(GNUInstallDirs)
install(TARGETS PID_Control
    BUNDLE DESTINATION .
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

if(QT_VERSION_MAJOR EQUAL 6)
    qt_finalize_executable(PID_Control)
endif()
