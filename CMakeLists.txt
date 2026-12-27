# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(k-pad)

target_sources(app PRIVATE 
    src/main.c
    src/ble/ble.c
    src/hid/hid.c
    src/hid/hid_ble.c
    src/keymap/keymap.c
    src/kbd/kbd.c
    src/dfu/dfu.c
    src/dfu/dfu_ble.c
)

target_include_directories(app PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
