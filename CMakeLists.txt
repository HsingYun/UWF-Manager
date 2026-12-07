# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 HsingYun (iakext@gmail.com)

cmake_minimum_required(VERSION 3.22)
project(UWF LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOUIC OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
option(UWF_SANITIZE "Build with AddressSanitizer + UBSan (Clang/GCC only)" OFF)
option(UWF_BUILD_TESTS "Build UWF test suites" OFF)
option(UWF_ENABLE_FAILURE_SOLVER "Enable optional abstract-interface failure inference" ON)
option(UWF_BUILD_DESIGN_TOOLS "Build offline UI design preview tools" ON)

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")

include(UwfBuild)
