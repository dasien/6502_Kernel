# Source CMakeLists.txt - Build the main executable

# Common source files
set(SOURCES
    main.cpp
    computer/Memory.cpp
    computer/BlockDevice.cpp
    computer/ACIA.cpp
    computer/ModemProtocol.cpp
    computer/CPU6502.cpp
    computer/ResetCircuit.cpp
    computer/TimingCircuit.cpp
    computer/Mouse.cpp
    computer/Computer6502.cpp
    computer/VIC.cpp
    computer/PIA.cpp
    computer/SID.cpp
    computer/RTC.cpp
    computer/PowerSwitch.cpp
    computer/MapFileParser.cpp
)

# Qt headers that need MOC processing
set(QT_HEADERS)

if(QT_FOUND)
    # Add Qt-specific source files. Modem.cpp links Qt Network and is GUI-only;
    # it must never reach the headless test targets (which compile the bare ACIA).
    list(APPEND SOURCES
        ui/DisplayWidget.cpp
        ui/MainWindow.cpp
        computer/Modem.cpp
    )

    # Add Qt headers for MOC processing
    list(APPEND QT_HEADERS
        ${CMAKE_SOURCE_DIR}/include/ui/DisplayWidget.h
        ${CMAKE_SOURCE_DIR}/include/ui/MainWindow.h
        ${CMAKE_SOURCE_DIR}/include/computer/Modem.h
    )

    # SID audio bridge (QAudioSink) is only built when Qt Multimedia is present.
    if(QT_MULTIMEDIA_FOUND)
        list(APPEND SOURCES computer/SidAudio.cpp)
        list(APPEND QT_HEADERS ${CMAKE_SOURCE_DIR}/include/computer/SidAudio.h)
    endif()
endif()

# Create executable
add_executable(6502-kernel ${SOURCES} ${QT_HEADERS})

# Add include directories for organized structure
target_include_directories(6502-kernel PRIVATE 
    ${CMAKE_SOURCE_DIR}/include/computer
    ${CMAKE_SOURCE_DIR}/include/ui
    ${CMAKE_SOURCE_DIR}/include
)

if(QT_FOUND)
    # Link Qt libraries and define QT_GUI
    if(QT_VERSION EQUAL 6)
        target_link_libraries(6502-kernel Qt6::Core Qt6::Widgets Qt6::Network)
    else()
        target_link_libraries(6502-kernel Qt5::Core Qt5::Widgets Qt5::Network)
    endif()

    # Define QT_GUI to enable Qt code paths
    target_compile_definitions(6502-kernel PRIVATE QT_GUI=1)

    # Link Qt Multimedia and enable the SID audio bridge when available.
    if(QT_MULTIMEDIA_FOUND)
        if(QT_VERSION EQUAL 6)
            target_link_libraries(6502-kernel Qt6::Multimedia)
        else()
            target_link_libraries(6502-kernel Qt5::Multimedia)
        endif()
        target_compile_definitions(6502-kernel PRIVATE HAVE_SID_AUDIO=1)
    endif()
else()
    message(STATUS "Building console-only version (Qt not found)")
endif()