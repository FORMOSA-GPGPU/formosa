# SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
#
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.14...3.28)
project(formosa_sdk_consumer LANGUAGES C CXX)

# A project can reconfigure against a different SDK in the same build tree.
set(stale_package "${CMAKE_CURRENT_BINARY_DIR}/previous-sdk")
file(WRITE "${stale_package}/SimtsimConfig.cmake"
  "message(FATAL_ERROR \"Formosa selected SIMTSim from a previous SDK\")\n")
set(Simtsim_DIR "${stale_package}" CACHE PATH "Previously selected SIMTSim")
set(previous_selection "${Simtsim_DIR}")
find_package(Formosa CONFIG REQUIRED)
if(NOT previous_selection STREQUAL Simtsim_DIR)
  message(FATAL_ERROR "Formosa changed the consumer's Simtsim_DIR")
endif()

add_executable(formosa_sdk_consumer consumer.cc)
target_link_libraries(formosa_sdk_consumer PRIVATE Formosa::formosa-hal)

# Exercise the same C API without a C++ compiler supplying its own runtime.
configure_file(consumer.cc consumer.c COPYONLY)
add_executable(formosa_sdk_c_consumer "${CMAKE_CURRENT_BINARY_DIR}/consumer.c")
target_link_libraries(formosa_sdk_c_consumer PRIVATE Formosa::formosa-hal)
