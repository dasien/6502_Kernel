# 6502 Kernel Test Suite
cmake_minimum_required(VERSION 3.20)

# Find or fetch Google Test
include(FetchContent)
FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG        v1.14.0
    GIT_SHALLOW    TRUE
)
# For Windows: Prevent overriding parent project's compiler/linker settings
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# Create unit test executable for advanced commands
add_executable(kernel_tests
    test_advanced_commands.cpp
)

target_link_libraries(kernel_tests
    gtest_main
    gtest
)

target_include_directories(kernel_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(kernel_tests PRIVATE cxx_std_20)

# Create unit test executable for the CPU ALU (ADC/SBC/CMP, binary and BCD)
add_executable(cpu_alu_tests
    test_cpu_alu.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
)

target_link_libraries(cpu_alu_tests
    gtest_main
    gtest
)

target_include_directories(cpu_alu_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(cpu_alu_tests PRIVATE cxx_std_20)

# Hardware interrupt path (IRQ/NMI dispatch) and the 65C02 processor-control
# instructions (WAI/STP). The v2.2 interrupt path drives the 60Hz timer and the
# NMI stop key but was only ever exercised through those features.
add_executable(cpu_interrupt_tests
    test_cpu_interrupts.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
)

target_link_libraries(cpu_interrupt_tests
    gtest_main
    gtest
)

target_include_directories(cpu_interrupt_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(cpu_interrupt_tests PRIVATE cxx_std_20)

# Cycle-count accuracy for every defined 65C02 opcode, against datasheet reference
# data. Guards the bus helpers against re-introducing the double-charge that put
# every instruction over (JSR cost 11 cycles instead of 6).
add_executable(cpu_cycle_tests
    test_cpu_cycles.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
)

target_link_libraries(cpu_cycle_tests gtest_main gtest)

target_include_directories(cpu_cycle_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(cpu_cycle_tests PRIVATE cxx_std_20)

# Create unit test executable for the bankable module slot (Memory bank routing)
add_executable(memory_banking_tests
    test_memory_banking.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
)

target_link_libraries(memory_banking_tests
    gtest_main
    gtest
)

target_include_directories(memory_banking_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(memory_banking_tests PRIVATE cxx_std_20)

# Create unit test executable for the block device (MFC-DOS storage foundation:
# $FE24-$FE28 registers + host disk.img sector read/write)
add_executable(block_device_tests
    test_block_device.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
)

target_link_libraries(block_device_tests
    gtest_main
    gtest
)

target_include_directories(block_device_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

# The image-claim test spawns the real mkdisk, because whether the tool honours a
# running machine's claim is the whole point and cannot be checked in-process.
add_dependencies(block_device_tests mkdisk)
target_compile_definitions(block_device_tests PRIVATE
    MFC_MKDISK="$<TARGET_FILE:mkdisk>")

target_compile_features(block_device_tests PRIVATE cxx_std_20)

# Create test executable for the DOS block-device primitives (runs the real
# dos.rom 6502 routines that drive the $FE24-$FE28 registers).
add_executable(dos_blockio_tests
    test_dos_blockio.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

target_link_libraries(dos_blockio_tests
    gtest_main
    gtest
)

target_include_directories(dos_blockio_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(dos_blockio_tests PRIVATE cxx_std_20)

# The DOS addresses the FAT16 and DESK tests peek at or jump to come from mfc.inc,
# read at configure time; io_equates_agree holds mfc.inc to dos.asm.
set(MFC_INC_PATH ${CMAKE_SOURCE_DIR}/programs/common/mfc.inc)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${MFC_INC_PATH})
set(MFC_DOS_DEFINITIONS "")
foreach(_name DOS_WARM DOS_CWD_NAME DOS_CWD_CLUS DOS_PTR2 FS_NEWDRAWER FS_DROPDRAWER
              FS_E_NAME FS_E_NOTROOT FS_E_EXISTS FS_E_NOTFOUND FS_E_NOTEMPTY FS_E_WRITE)
    file(STRINGS ${MFC_INC_PATH} _line REGEX "^${_name}[ \t]*=")
    if(NOT _line MATCHES "=[ \t]*\\$([0-9A-Fa-f]+)")
        message(FATAL_ERROR "${_name} not found in ${MFC_INC_PATH}")
    endif()
    list(APPEND MFC_DOS_DEFINITIONS MFC_${_name}=0x${CMAKE_MATCH_1})
endforeach()

# Create test executable for the DOS FAT16 driver (runs the real dos.rom 6502
# mount + directory + file-read routines against a built FAT16 image)
add_executable(dos_fat16_tests
    test_dos_fat16.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

target_link_libraries(dos_fat16_tests
    gtest_main
    gtest
)

target_include_directories(dos_fat16_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(dos_fat16_tests PRIVATE cxx_std_20)
target_compile_definitions(dos_fat16_tests PRIVATE ${MFC_DOS_DEFINITIONS})

# Spike: emulated 6551 ACIA + ported XMODEM receiver (headless end-to-end)
add_executable(acia_xmodem_tests
    test_acia_xmodem.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

target_link_libraries(acia_xmodem_tests gtest_main gtest)

target_include_directories(acia_xmodem_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(acia_xmodem_tests PRIVATE cxx_std_20)

# Regression test for the kernel PRINT_CHAR ABI contract (preserves A/X/Y,
# returns A=char, drops control chars without rendering a glyph). Runs the real
# kernel ROM and calls PRINT_CHAR via the $FF00 jump table.
add_executable(print_char_tests
    test_print_char.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

target_link_libraries(print_char_tests gtest_main gtest)

target_include_directories(print_char_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(print_char_tests PRIVATE cxx_std_20)

# ModemProtocol unit tests (Hayes AT parser + telnet IAC filter). Pure logic,
# NO Qt Network -- exercises the protocol via a mock host.
add_executable(modem_tests
    test_modem.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ModemProtocol.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
)

target_link_libraries(modem_tests gtest_main gtest)

target_include_directories(modem_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(modem_tests PRIVATE cxx_std_20)

# VIC character-plane unit test: full 8-bit CP437 glyphs; reverse via attribute.
add_executable(vic_charplane_tests
    test_vic_charplane.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
)

target_link_libraries(vic_charplane_tests gtest_main gtest)

target_include_directories(vic_charplane_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(vic_charplane_tests PRIVATE cxx_std_20)

# VIC soft-font unit test: the $FE62-$FE64 port, font sets, and the safety defaults
# that stop a program leaving the shell with an unreadable font. Device-only, no Qt.
add_executable(vic_softfont_tests
    test_vic_softfont.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
)

target_link_libraries(vic_softfont_tests gtest_main gtest)

target_include_directories(vic_softfont_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(vic_softfont_tests PRIVATE cxx_std_20)

# VIC soft-palette unit test: sixteen loadable colour slots. Every attribute
# names slots rather than colours, so the palette is what decides how the whole
# machine looks -- and it is chip state, like the font, because whoever owns the
# screen owns it. Device-only, no Qt.
add_executable(vic_palette_tests
    test_vic_palette.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
)

target_link_libraries(vic_palette_tests gtest_main gtest)

target_include_directories(vic_palette_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(vic_palette_tests PRIVATE cxx_std_20)

add_test(NAME vic_palette COMMAND vic_palette_tests)

# VIC raster: the line the beam is on, the latch, and which mid-frame changes make a
# band the renderer draws separately. Device-only, no Qt.
add_executable(vic_raster_tests
    test_vic_raster.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
)

target_link_libraries(vic_raster_tests gtest_main gtest)

target_include_directories(vic_raster_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(vic_raster_tests PRIVATE cxx_std_20)

add_test(NAME vic_raster COMMAND vic_raster_tests)

# VIC fine-scroll unit test: the chip-side contract the renderer reads, and that
# fine scrolling is off unless a program asks for it. Device-only, no Qt.
add_executable(vic_finescroll_tests
    test_vic_finescroll.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
)

target_link_libraries(vic_finescroll_tests gtest_main gtest)

target_include_directories(vic_finescroll_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(vic_finescroll_tests PRIVATE cxx_std_20)

# VIC sprite unit test: the register block, and that sprites are off unless asked for.
# Device-only, no Qt.
add_executable(vic_sprite_tests
    test_vic_sprites.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
)

target_link_libraries(vic_sprite_tests gtest_main gtest)

target_include_directories(vic_sprite_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(vic_sprite_tests PRIVATE cxx_std_20)

# SID sound-chip unit test: register map + oscillator/ADSR synthesis. Self-
# contained (SID has no other device deps), like the VIC char-plane test.
add_executable(sid_tests
    test_sid.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
)

target_link_libraries(sid_tests gtest_main gtest)

target_include_directories(sid_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(sid_tests PRIVATE cxx_std_20)

# RTC unit test: register map + BCD host-time snapshot (injectable time source).
# Self-contained (RTC has no other device deps).
add_executable(rtc_tests
    test_rtc.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
)

target_link_libraries(rtc_tests gtest_main gtest)

target_include_directories(rtc_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(rtc_tests PRIVATE cxx_std_20)

# PIA key-state unit test: the live held-key register ($FE0F) that lets an action
# game move and fire at once. The test itself only touches PIA, but PIA calls
# CPU6502::setIrqLine for the periodic timer and CPU6502 needs Memory, which
# needs every device -- hence the same source list as memory_banking_tests. No
# Qt: PIA's file-dialog code is behind QT_GUI, which is not defined here.
add_executable(pia_keystate_tests
    test_pia_keystate.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
)

target_link_libraries(pia_keystate_tests gtest_main gtest)

target_include_directories(pia_keystate_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(pia_keystate_tests PRIVATE cxx_std_20)

# Headless test of the 6502 serial terminal's ANSI engine (programs/term).
# Runs the real TERM blob; the C++ side feeds ANSI and asserts on the screen.
# EDIT's title card, on the real 6502 blob. EDIT had no suite before this.
add_executable(edit_splash_tests
    test_edit_splash.cpp
    test_edit_refresh.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

target_link_libraries(edit_splash_tests gtest_main gtest)

target_include_directories(edit_splash_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(edit_splash_tests PRIVATE cxx_std_20)

add_executable(term_ansi_tests
    test_term_ansi.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

target_link_libraries(term_ansi_tests gtest_main gtest)

target_include_directories(term_ansi_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(term_ansi_tests PRIVATE cxx_std_20)

# Headless test of the terminal's XMODEM receive (^R) to the FAT16 disk.
add_executable(term_xmodem_tests
    test_term_xmodem.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

target_link_libraries(term_xmodem_tests gtest_main gtest)

target_include_directories(term_xmodem_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(term_xmodem_tests PRIVATE cxx_std_20)

# IRC chat-client end-to-end test (runs the real irc.bin blob)
add_executable(irc_tests
    test_irc.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

target_link_libraries(irc_tests gtest_main gtest)

target_include_directories(irc_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(irc_tests PRIVATE cxx_std_20)

# GOPHER end-to-end test (runs the real gopher.bin blob). Stands in for the
# modem and a Gopher server over the ACIA and asserts on the rendered screen.
add_executable(gopher_tests
    test_gopher.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

target_link_libraries(gopher_tests gtest_main gtest)

target_include_directories(gopher_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(gopher_tests PRIVATE cxx_std_20)

# VENTURE (programs/venture): drives the real 6502 blob through the PIA control
# port and reads the screen back. A real-time game cannot be checked by
# compiling it.
# KERNEL PANIC (programs/kpanic): the real blob, driven headlessly. Steps 1-6
# were tuned against a host-C replica of the game's logic because nothing could
# test a .PRG; this drives the shipped binary instead.
# SYSTEM/STARTUP.CFG, the boot config. Each test builds its own machine because
# the disk has to be in the drive before power-on, which the shared booted
# fixture cannot express.
add_executable(dos_startup_tests
    test_dos_startup.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

target_link_libraries(dos_startup_tests gtest_main gtest)

target_include_directories(dos_startup_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
    ${CMAKE_SOURCE_DIR}/tests
)

target_compile_features(dos_startup_tests PRIVATE cxx_std_20)

# The ROMs are what this test is actually testing, and nothing else in this file
# declares that dependency -- building a single test target then leaves you
# running the previous ROM, which reads exactly like the feature not working.
foreach(_rom dos_rom kernel_rom)
    if(TARGET ${_rom})
        add_dependencies(dos_startup_tests ${_rom})
    endif()
endforeach()

add_test(NAME dos_startup COMMAND dos_startup_tests)

# VAULT and FRONTIER assert their own background at startup. Neither game has a
# harness of its own, so these went in untested; what is at risk is the CALL
# still being there after someone rearranges main(), not the mechanism, which
# VENTURE and KPANIC already prove. Device-level, no label files needed.
add_executable(game_colour_tests
    test_game_colours.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

target_link_libraries(game_colour_tests gtest_main gtest)

target_include_directories(game_colour_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(game_colour_tests PRIVATE cxx_std_20)

foreach(_b vault_bin frontier_bin)
    if(TARGET ${_b})
        add_dependencies(game_colour_tests ${_b})
    endif()
endforeach()

add_test(NAME game_colours COMMAND game_colour_tests)

add_executable(kpanic_tests
    test_kpanic.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

target_link_libraries(kpanic_tests gtest_main gtest)

target_include_directories(kpanic_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
    ${CMAKE_SOURCE_DIR}/tests
)

target_compile_features(kpanic_tests PRIVATE cxx_std_20)

if(TARGET kpanic_bin)
    add_dependencies(kpanic_tests kpanic_bin)
endif()

add_test(NAME kpanic COMMAND kpanic_tests)

# SAY (programs/say): S.A.M. on MFC. RECITER against the reference phonemes, and
# the voice's length and pitch on machine time, which is what proves the 1 MHz
# switch is doing its job.
add_executable(say_tests
    test_say.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)
target_link_libraries(say_tests gtest_main gtest)
target_include_directories(say_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)
target_compile_definitions(say_tests PRIVATE MFC_TEST_DATA="${CMAKE_SOURCE_DIR}/tests/data"
    MFC_VENDOR="${CMAKE_SOURCE_DIR}/vendor")
target_compile_features(say_tests PRIVATE cxx_std_20)
if(TARGET say_bin)
    add_dependencies(say_tests say_bin)
endif()
add_test(NAME say COMMAND say_tests)

add_executable(venture_tests
    test_venture.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

target_link_libraries(venture_tests gtest_main gtest)

target_include_directories(venture_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

target_compile_features(venture_tests PRIVATE cxx_std_20)

# The layout tests proof-read the room pictures out of venture.c itself. A copy of
# them in the test would pass forever while the shipped room was unwinnable.
target_compile_definitions(venture_tests PRIVATE
    VENTURE_SRC_DIR="${CMAKE_SOURCE_DIR}/programs/venture")

# Create integration test executable that tests real 6502 monitor commands
add_executable(monitor_integration_tests
    test_monitor_integration.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

# Include directories
target_include_directories(monitor_integration_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

# Add compiler flags
target_compile_features(monitor_integration_tests PRIVATE cxx_std_20)

# Add unit tests to CTest
add_test(NAME kernel_unit_tests
    COMMAND kernel_tests)

# Add CPU ALU unit tests to CTest
add_test(NAME cpu_alu_unit_tests
    COMMAND cpu_alu_tests)

# Add module-slot bank-routing unit tests to CTest
add_test(NAME cpu_interrupt_unit_tests
    COMMAND cpu_interrupt_tests)

add_test(NAME cpu_cycle_unit_tests
    COMMAND cpu_cycle_tests)

add_test(NAME memory_banking_unit_tests
    COMMAND memory_banking_tests)

# Add block-device unit tests to CTest
add_test(NAME block_device_unit_tests
    COMMAND block_device_tests)

# Add DOS block-I/O tests to CTest (runs the dos.rom 6502 sector primitives)
add_test(NAME dos_blockio_tests
    COMMAND dos_blockio_tests)

# Add DOS FAT16 driver tests to CTest (mount + directory + file read)
add_test(NAME dos_fat16_tests
    COMMAND dos_fat16_tests)

# FAT16 reader round-trip (root + drawers) — header-only, no emulator needed.
add_executable(fat16_roundtrip_tests test_fat16_roundtrip.cpp)
target_link_libraries(fat16_roundtrip_tests gtest_main gtest)
target_include_directories(fat16_roundtrip_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(fat16_roundtrip_tests PRIVATE cxx_std_20)
add_test(NAME fat16_roundtrip COMMAND fat16_roundtrip_tests)

# Add integration test to CTest
add_test(NAME monitor_integration
    COMMAND monitor_integration_tests)

# Add the ACIA + XMODEM spike test to CTest
add_test(NAME acia_xmodem
    COMMAND acia_xmodem_tests)

# Add the PRINT_CHAR ABI-contract regression test to CTest
add_test(NAME print_char
    COMMAND print_char_tests)

# Add the ModemProtocol (AT parser + telnet IAC) unit tests to CTest
add_test(NAME modem
    COMMAND modem_tests)

# Add the serial-terminal ANSI engine test to CTest
add_test(NAME term_ansi
    COMMAND term_ansi_tests)

add_test(NAME edit_splash
    COMMAND edit_splash_tests)

# Add the terminal XMODEM-receive test to CTest
add_test(NAME term_xmodem
    COMMAND term_xmodem_tests)

# Add the IRC chat-client end-to-end test to CTest
add_test(NAME irc
    COMMAND irc_tests)

add_test(NAME gopher
    COMMAND gopher_tests)

add_test(NAME venture
    COMMAND venture_tests)

# Add the VIC character-plane (8-bit CP437) unit test to CTest
add_test(NAME vic_charplane
    COMMAND vic_charplane_tests)

# Add the VIC soft-font unit test to CTest
add_test(NAME vic_softfont
    COMMAND vic_softfont_tests)

# Add the VIC fine-scroll unit test to CTest
add_test(NAME vic_finescroll
    COMMAND vic_finescroll_tests)

# Add the VIC sprite unit test to CTest
add_test(NAME vic_sprites
    COMMAND vic_sprite_tests)

# Add the SID sound-chip unit test to CTest
add_test(NAME sid
    COMMAND sid_tests)

# Add the RTC unit test to CTest
add_test(NAME rtc
    COMMAND rtc_tests)

# Add the PIA key-state (held-key port) unit test to CTest
add_test(NAME pia_keystate
    COMMAND pia_keystate_tests)

# The machine's clock: runCycles() must deliver the speed clockHz() advertises, and
# the jiffy IRQ must come out of it. Same source list as pia_keystate_tests -- the
# whole machine, no Qt.
add_executable(clock_tests
    test_clock.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

target_link_libraries(clock_tests gtest_main gtest)

target_include_directories(clock_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

add_test(NAME clock
    COMMAND clock_tests)


# The mouse ($FED5-$FEDB): the device alone, then routed through Memory with the
# whole machine wired as Computer6502 wires it. Same source list as clock_tests.
add_executable(mouse_tests
    test_mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

target_link_libraries(mouse_tests gtest_main gtest)

target_include_directories(mouse_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

add_test(NAME mouse
    COMMAND mouse_tests)

# Kernel 4.5's GUI set ($FF48-$FF57), the STOP-key clear gated on PTR_SHOWN and the
# RESET clear of GUI_RETURN, on the real kernel.rom. Same source list as mouse_tests.
add_executable(gui_kernel_tests
    test_gui_kernel.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

target_link_libraries(gui_kernel_tests gtest_main gtest)

target_include_directories(gui_kernel_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
)

add_test(NAME gui_kernel
    COMMAND gui_kernel_tests)

# DESK (GUI slice 1): the 21-byte launcher on a real disk, the GUI ROM in bank 2 and
# its quit sequence, driven from the ] prompt. Boots from a disk image holding the
# real DESK.PRG, so the ROMs and the program are built first.
add_executable(gui_desk_tests
    test_gui_desk.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)

target_link_libraries(gui_desk_tests gtest_main gtest)

# The paint check of the dialog's open and close drives the real Qt renderer, offscreen.
if(QT_FOUND)
    target_sources(gui_desk_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/src/ui/DisplayWidget.cpp
        ${CMAKE_SOURCE_DIR}/include/ui/DisplayWidget.h)
    if(QT_VERSION EQUAL 6)
        target_link_libraries(gui_desk_tests Qt6::Core Qt6::Widgets)
    else()
        target_link_libraries(gui_desk_tests Qt5::Core Qt5::Widgets)
    endif()
    target_include_directories(gui_desk_tests PRIVATE ${CMAKE_SOURCE_DIR}/include/ui)
    target_compile_definitions(gui_desk_tests PRIVATE MFC_QT_PAINT=1)
endif()

target_include_directories(gui_desk_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/computer
    ${CMAKE_SOURCE_DIR}/tests
)

target_compile_features(gui_desk_tests PRIVATE cxx_std_20)

target_compile_definitions(gui_desk_tests PRIVATE
    ${MFC_DOS_DEFINITIONS}
    DESK_PRG_PATH="${CMAKE_BINARY_DIR}/programs/desk/desk/DESK.PRG"
    DESK_FNT_PATH="${CMAKE_SOURCE_DIR}/programs/desk/DESK.FNT"
    HELLO_PRG_PATH="${CMAKE_BINARY_DIR}/programs/hello/hello/HELLO.PRG"
    GUI_ROM_PATH="${CMAKE_BINARY_DIR}/kernel/gui.rom"
    GUI_LBL_PATH="${CMAKE_BINARY_DIR}/kernel/gui.lbl"
    TEST_PRG_DIR="${CMAKE_BINARY_DIR}/tests/programs")

foreach(_dep dos_rom kernel_rom gui_rom desk_prg)
    if(TARGET ${_dep})
        add_dependencies(gui_desk_tests ${_dep})
    endif()
endforeach()

add_test(NAME gui_desk
    COMMAND gui_desk_tests)

# The Qt renderer paints a banded frame's colours from the endFrame snapshot. Needs Qt
# (offscreen platform); skipped when the build is console-only.
set(DISPLAY_QT_SOURCES
    ${CMAKE_SOURCE_DIR}/src/ui/DisplayWidget.cpp
    ${CMAKE_SOURCE_DIR}/include/ui/DisplayWidget.h
    ${CMAKE_SOURCE_DIR}/src/computer/Computer6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/CPU6502.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Memory.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/SID.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/RTC.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/PowerSwitch.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/BlockDevice.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ACIA.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/ResetCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/TimingCircuit.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/Mouse.cpp
    ${CMAKE_SOURCE_DIR}/src/computer/MapFileParser.cpp
)
if(QT_FOUND)
    add_executable(display_band_colour_tests
        test_display_band_colour.cpp
        ${DISPLAY_QT_SOURCES}
    )
    if(QT_VERSION EQUAL 6)
        target_link_libraries(display_band_colour_tests gtest_main gtest Qt6::Core Qt6::Widgets)
    else()
        target_link_libraries(display_band_colour_tests gtest_main gtest Qt5::Core Qt5::Widgets)
    endif()
    target_include_directories(display_band_colour_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/include
        ${CMAKE_SOURCE_DIR}/include/computer
        ${CMAKE_SOURCE_DIR}/include/ui
    )
    target_compile_features(display_band_colour_tests PRIVATE cxx_std_20)
    add_test(NAME display_band_colour COMMAND display_band_colour_tests)
endif()

# Add custom test for ROM validation
add_test(NAME validate_kernel_rom
    COMMAND ${CMAKE_COMMAND}
    -DROM_FILE=${CMAKE_BINARY_DIR}/kernel/kernel.rom
    -P ${CMAKE_SOURCE_DIR}/tests/scripts/validate_rom.cmake)

# Add custom test for memory layout validation
add_test(NAME validate_memory_layout
    COMMAND ${CMAKE_COMMAND}
    -DMAP_FILE=${CMAKE_BINARY_DIR}/kernel/kernel.map
    -P ${CMAKE_SOURCE_DIR}/tests/scripts/validate_memory_layout.cmake)

# Drift guard: the I/O register addresses appear in both src/kernel/kernel_vars.inc
# (the ROM side) and programs/common/mfc.inc (the program side). Neither file is a
# subset of the other, so neither can include the other; this compares the overlap.
add_test(NAME io_equates_agree
    COMMAND ${CMAKE_COMMAND}
    -DKERNEL_VARS=${CMAKE_SOURCE_DIR}/src/kernel/kernel_vars.inc
    -DMFC_INC=${CMAKE_SOURCE_DIR}/programs/common/mfc.inc
    -DDOS_ASM=${CMAKE_SOURCE_DIR}/src/kernel/dos/dos.asm
    -P ${CMAKE_SOURCE_DIR}/tests/scripts/check_io_equates.cmake)

# Drift guard: the GUI toolkit's entry table and reason codes, as programs see them in
# mfc.inc, against the built module; and the reason codes' C names in mfcgui.h against
# mfc.inc.
add_test(NAME gui_abi
    COMMAND ${CMAKE_COMMAND}
    -DMFC_INC=${CMAKE_SOURCE_DIR}/programs/common/mfc.inc
    -DMFCGUI_H=${CMAKE_SOURCE_DIR}/programs/common/mfcgui.h
    -DGUI_ASM=${CMAKE_SOURCE_DIR}/src/kernel/gui/gui.asm
    -DKERNEL_VARS=${CMAKE_SOURCE_DIR}/src/kernel/kernel_vars.inc
    -DGUI_ROM=${CMAKE_BINARY_DIR}/kernel/gui.rom
    -DGUI_LBL=${CMAKE_BINARY_DIR}/kernel/gui.lbl
    -P ${CMAKE_SOURCE_DIR}/tests/scripts/check_gui_abi.cmake)

# Drift guard: the GUI header's offsets in gui.asm against the design's file layout
# (docs/gui_os_design.md, Question 6), which the DESK tests cannot check: they build their
# headers from the same equates.
add_test(NAME gui_header_layout
    COMMAND ${CMAKE_COMMAND}
    -DDESIGN_DOC=${CMAKE_SOURCE_DIR}/docs/gui_os_design.md
    -DGUI_ASM=${CMAKE_SOURCE_DIR}/src/kernel/gui/gui.asm
    -P ${CMAKE_SOURCE_DIR}/tests/scripts/check_gui_header_layout.cmake)

# Drift guard: no two names may claim one I/O register or ABI entry. The name
# comparison above cannot see two different names landing on one address, which is
# how the frame counter and the palette both took $FECB on different branches.
file(GLOB _io_headers ${CMAKE_SOURCE_DIR}/include/computer/*.h)
string(REPLACE ";" "|" _io_headers "${_io_headers}")
# spr2c packs the art three programs are drawn from. Pins its byte layout and that
# malformed art fails the build instead of drawing wrong.
add_test(NAME spr2c_art
    COMMAND ${CMAKE_COMMAND}
    -DSPR2C=$<TARGET_FILE:spr2c>
    -DWORK=${CMAKE_BINARY_DIR}/spr2c_test
    -P ${CMAKE_SOURCE_DIR}/tests/scripts/check_spr2c.cmake)

# png2art is a hand-run developer tool; only these tests run it.
add_test(NAME png2art_sprite
    COMMAND ${CMAKE_COMMAND}
    -DPNG2ART=$<TARGET_FILE:png2art>
    -DSPR2C=$<TARGET_FILE:spr2c>
    -DDATA=${CMAKE_SOURCE_DIR}/tests/data/png2art
    -DVIC_CPP=${CMAKE_SOURCE_DIR}/src/computer/VIC.cpp
    -DWORK=${CMAKE_BINARY_DIR}/png2art_test
    -P ${CMAKE_SOURCE_DIR}/tests/scripts/check_png2art.cmake)
add_test(NAME png2art_errors
    COMMAND ${CMAKE_COMMAND}
    -DPNG2ART=$<TARGET_FILE:png2art>
    -DDATA=${CMAKE_SOURCE_DIR}/tests/data/png2art
    -DWORK=${CMAKE_BINARY_DIR}/png2art_errors_work
    -P ${CMAKE_SOURCE_DIR}/tests/scripts/check_png2art_errors.cmake)

# A write that fails after fopen (fflush/ferror/fclose) needs /dev/full; the script prints a
# skip token where there is none, so ctest reports SKIPPED rather than PASSED.
add_test(NAME png2art_write_error
    COMMAND ${CMAKE_COMMAND}
    -DPNG2ART=$<TARGET_FILE:png2art>
    -DDATA=${CMAKE_SOURCE_DIR}/tests/data/png2art
    -DWORK=${CMAKE_BINARY_DIR}/png2art_full_work
    -P ${CMAKE_SOURCE_DIR}/tests/scripts/check_png2art_full.cmake)
set_tests_properties(png2art_write_error PROPERTIES SKIP_REGULAR_EXPRESSION "ctest-skip-token:png2art_write_error:no-dev-full")

# Drift guard: every command in the DOS's verb table is named by some HELP line.
# SHUTDOWN and BANKS both ran for months without being listed.
add_test(NAME dos_help_lists_every_verb
    COMMAND ${CMAKE_COMMAND}
    -DDOS_ASM=${CMAKE_SOURCE_DIR}/src/kernel/dos/dos.asm
    -P ${CMAKE_SOURCE_DIR}/tests/scripts/check_dos_help.cmake)

add_test(NAME io_addresses_unique
    COMMAND ${CMAKE_COMMAND}
    "-DASM_FILES=${CMAKE_SOURCE_DIR}/src/kernel/kernel_vars.inc|${CMAKE_SOURCE_DIR}/programs/common/mfc.inc|${CMAKE_SOURCE_DIR}/src/kernel/dos/dos.asm"
    "-DCPP_FILES=${_io_headers}"
    -P ${CMAKE_SOURCE_DIR}/tests/scripts/check_io_unique.cmake)

# Drift guard: no two DOS page-3 variables may share an address. They are
# allocated by reading the list and taking the next free byte, which fails
# silently when two are added weeks apart -- DOS_THEME landed on DOS_W_ERR that
# way, so every disk write reverted the display colours.
add_test(NAME dos_vars_unique
    COMMAND ${CMAKE_COMMAND}
    -DDOS_ASM=${CMAKE_SOURCE_DIR}/src/kernel/dos/dos.asm
    -P ${CMAKE_SOURCE_DIR}/tests/scripts/check_dos_vars.cmake)

# Drift guard: the canonical 65C02 opcode table (docs/opcode_table_65c02.md and
# src/kernel/assembler/opcodes_65c02.inc) is generated from CPU6502's handler map.
# This test regenerates in --check mode and fails if the committed table is stale,
# so the assembler/disassembler table can never silently diverge from the CPU.
find_program(PYTHON3_EXECUTABLE NAMES python3 python)
if(PYTHON3_EXECUTABLE)
    add_test(NAME opcode_table_current
        COMMAND ${PYTHON3_EXECUTABLE}
        ${CMAKE_SOURCE_DIR}/tools/gen_opcode_table.py --check)
else()
    message(WARNING "python3 not found - skipping opcode_table_current test")
endif()

# Drift guard: the GUI's proportional font (programs/desk/DESK.FNT) is generated from
# the CP437 ROM glyphs by tools/mkfont; this fails if the committed file differs from
# the generator's output.
add_test(NAME font_current
    COMMAND ${CMAKE_COMMAND}
    -DMKFONT=$<TARGET_FILE:mkfont>
    -DCOMMITTED=${CMAKE_SOURCE_DIR}/programs/desk/DESK.FNT
    -DWORK=${CMAKE_BINARY_DIR}/font_current_test
    -P ${CMAKE_SOURCE_DIR}/tests/scripts/check_font_current.cmake)

# Architectural guard: kernel.asm is the BIOS, monitor.asm is the interactive
# monitor in bank 4. They are separate link units, so the assembler already stops
# either side naming the other's labels. What it cannot see is that monitor.asm
# reaches the BIOS through hand-written equates to $FF00 addresses: insert an entry
# into the middle of the jump table and every equate below it still assembles
# cleanly while pointing one slot off. This checks each equate against the table it
# claims to name, and the bank's entry addresses against the constants the kernel
# jumps to.
if(PYTHON3_EXECUTABLE)
    add_test(NAME kernel_bios_monitor_split
        COMMAND ${PYTHON3_EXECUTABLE}
        ${CMAKE_SOURCE_DIR}/tests/scripts/check_kernel_split.py
        ${CMAKE_SOURCE_DIR}/src/kernel)
else()
    message(WARNING "python3 not found - skipping kernel_bios_monitor_split test")
endif()

# Host-interop guard: a mkdisk-built image must be a FAT16 volume the host's own
# checker accepts. Images are meant to be mountable on macOS/Linux/Windows, and that
# was previously verified once by hand -- which went stale the moment drawers were
# added (their '.'/'..' entries carried a bad DIR_NTRes byte, so fsck.fat reported
# every image as damaged). This keeps it honest, and keeps fsck usable as the signal
# for genuine corruption such as the two FAT copies disagreeing.
find_program(FSCK_FAT_EXECUTABLE NAMES fsck.fat fsck.vfat dosfsck
             HINTS /sbin /usr/sbin)
if(FSCK_FAT_EXECUTABLE)
    add_test(NAME fat16_image_clean
        COMMAND ${CMAKE_COMMAND}
        -DMKDISK=$<TARGET_FILE:mkdisk>
        -DFSCK=${FSCK_FAT_EXECUTABLE}
        -DWORKDIR=${CMAKE_CURRENT_BINARY_DIR}
        -P ${CMAKE_SOURCE_DIR}/tests/scripts/validate_fat16_image.cmake)
else()
    message(STATUS "fsck.fat not found - skipping fat16_image_clean "
                   "(install dosfstools to check host FAT16 interop)")
endif()

# The same checker, applied to an image the GUEST wrote. fat16_image_clean only
# covers host-authored images; the corruption that actually costs data (orphaned
# chains, the two FATs disagreeing, damaged drawer entries) comes out of the DOS
# write path, so the integration suite fscks its own disk after a write workload.
# Without dosfstools the check reports SKIP rather than failing the suite.
if(FSCK_FAT_EXECUTABLE)
    target_compile_definitions(monitor_integration_tests PRIVATE
        MFC_FSCK_FAT="${FSCK_FAT_EXECUTABLE}")
    target_compile_definitions(dos_fat16_tests PRIVATE
        MFC_FSCK_FAT="${FSCK_FAT_EXECUTABLE}")
endif()

# examples/README.md tells users the shipped sources assemble in the built-in
# assembler. The suite builds every one of them so that promise cannot rot.
target_compile_definitions(monitor_integration_tests PRIVATE
    MFC_EXAMPLES_DIR="${CMAKE_SOURCE_DIR}/examples")