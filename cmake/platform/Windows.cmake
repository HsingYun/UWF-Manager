# SPDX-License-Identifier: GPL-3.0-or-later
# Windows implementation of the platform hooks used by the shared build.

# Adapter selection sets the same source and link variables on both platforms.
macro(uwf_select_platform_adapters)
    set(uwf_local_time ${UWF_WINDOWS_LOCAL_TIME_SOURCES})
    set(uwf_object_names ${UWF_OBJECT_NAME_COMPARISON_SOURCES})
    set(uwf_object_name_libraries kernel32)
    set(uwf_paths ${UWF_WINDOWS_PATH_OPERATIONS_SOURCES})
    set(uwf_view_platform_sources ${UWF_WINDOWS_VIEW_PLATFORM_SOURCES})
    set(uwf_overlay_platform_sources ${UWF_WINDOWS_OVERLAY_PLATFORM_SOURCES})
    set(uwf_design_font_sources ${UWF_WINDOWS_DESIGN_FONT_SOURCES})
    set(uwf_platform_backends UwfWindowsPlatform UwfWindowsUwfBackends UwfWindowsAdapters UwfWindowsInfrastructure)
    set(uwf_inactive_sources
        ${UWF_POSIX_LOCAL_TIME_SOURCES} ${UWF_QT_DESIGN_FONT_SOURCES}
        ${UWF_SIMULATED_OBJECT_NAME_COMPARISON_SOURCES} ${UWF_SIMULATED_PATH_OPERATIONS_SOURCES}
        ${UWF_QT_VIEW_PLATFORM_SOURCES} ${UWF_QT_OVERLAY_PLATFORM_SOURCES}
    )
endmacro()

# Component registration must update UWF_COMPONENT_TARGETS in the caller's scope.
macro(uwf_add_platform_components)
    uwf_add_component(UwfWindowsPlatform UWF_WINDOWS_PLATFORM_SOURCES)
    set_target_properties(UwfWindowsPlatform PROPERTIES AUTOMOC OFF)
    target_link_libraries(UwfWindowsPlatform
        PUBLIC UwfFoundation Qt6::Core
        PRIVATE UwfVersion advapi32 shell32 user32 userenv wtsapi32 wbemuuid ole32 oleaut32
    )
    if(MSVC OR NOT UWF_SANITIZE)
        target_link_libraries(UwfWindowsPlatform PRIVATE dbghelp)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set_source_files_properties("${PROJECT_SOURCE_DIR}/src/infrastructure/windows/process/CrashHandler.cpp" PROPERTIES COMPILE_OPTIONS "-fms-extensions")
    endif()

    uwf_add_component(UwfWindowsUwfBackends UWF_WINDOWS_UWF_BACKEND_SOURCES)
    set_target_properties(UwfWindowsUwfBackends PROPERTIES AUTOMOC OFF)
    target_link_libraries(UwfWindowsUwfBackends
        PUBLIC UwfDomain UwfCompatibilityRuntime UwfWindowsPlatform
        PRIVATE advapi32 ole32 oleaut32
    )

    uwf_add_component(UwfWindowsAdapters UWF_WINDOWS_ADAPTER_SOURCES)
    target_link_libraries(UwfWindowsAdapters
        PUBLIC UwfApplication UwfWindowsPlatform UwfWindowsUwfBackends
        PRIVATE advapi32 shell32 ole32 dxgi powrprof
    )

    add_library(UwfWindowsInfrastructure INTERFACE)
    target_link_libraries(UwfWindowsInfrastructure
        INTERFACE UwfWindowsAdapters UwfWindowsUwfBackends UwfWindowsPlatform
    )

    uwf_add_component(UwfSystemComposition UWF_SYSTEM_COMPOSITION_SOURCES)
    set_target_properties(UwfSystemComposition PROPERTIES AUTOMOC OFF)
    target_link_libraries(UwfSystemComposition PUBLIC UwfApplication PRIVATE UwfWindowsInfrastructure UwfCompatibilityRuntime UwfSessionComposition)

    target_link_libraries(UwfViewPlatform PRIVATE user32 dwmapi)
    target_link_libraries(UwfOverlayPlatform PRIVATE shell32 user32 dwmapi)
    uwf_add_component(UwfWindowsDesktopComposition UWF_WINDOWS_DESKTOP_COMPOSITION_SOURCES)
    set_target_properties(UwfWindowsDesktopComposition PROPERTIES AUTOMOC OFF)
    target_link_libraries(UwfWindowsDesktopComposition PUBLIC UwfDesktopComposition PRIVATE UwfSystemComposition UwfWindowsInfrastructure)
endmacro()

if(MSVC)
    include(UwfMsvcIncludes)
endif()

function(uwf_configure_platform_cpp_target target)

    set(_sanitize_enabled OFF)
    if(UWF_SANITIZE AND NOT MSVC)
        get_property(_uwf_is_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
        if(_uwf_is_multi_config)
            set(_uwf_has_debug OFF)
            foreach(_uwf_cfg IN LISTS CMAKE_CONFIGURATION_TYPES)
                if(_uwf_cfg STREQUAL "")
                    continue()
                endif()
                string(TOLOWER "${_uwf_cfg}" _uwf_cfg_lower)
                if(NOT _uwf_cfg_lower STREQUAL "debug")
                    message(FATAL_ERROR "UWF_SANITIZE=ON is only permitted for Debug configurations because it disables the CrashHandler minidump writer in non-Debug builds (CMAKE_CONFIGURATION_TYPES=${CMAKE_CONFIGURATION_TYPES}).")
                endif()
                set(_uwf_has_debug ON)
            endforeach()
            if(NOT _uwf_has_debug)
                message(FATAL_ERROR "UWF_SANITIZE=ON requires at least one Debug configuration in CMAKE_CONFIGURATION_TYPES.")
            endif()
        else()
            string(TOLOWER "${CMAKE_BUILD_TYPE}" _uwf_build_type_lower)
            if(NOT _uwf_build_type_lower STREQUAL "debug")
                message(FATAL_ERROR "UWF_SANITIZE=ON is only permitted for Debug builds because it disables the CrashHandler minidump writer.")
            endif()
        endif()
        set(_sanitize_enabled ON)
    endif()

    target_compile_definitions(${target} PRIVATE
        UNICODE _UNICODE _WIN32_DCOM NOMINMAX
    )
    if(_sanitize_enabled)
        target_compile_definitions(${target} PRIVATE UWF_SANITIZE)
    endif()

    if(MSVC)
        get_target_property(_uwf_qt_core_type Qt6::Core TYPE)
        if(_uwf_qt_core_type STREQUAL "STATIC_LIBRARY")
            set_target_properties(${target} PROPERTIES
                MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
            )
        else()
            set_target_properties(${target} PROPERTIES
                MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL"
            )
        endif()
        target_compile_options(${target} PRIVATE
            /utf-8 /Zc:__cplusplus
            /W4 /WX /permissive-
            /GS
            $<$<CONFIG:Release>:/Os>
            $<$<NOT:$<CONFIG:Debug>>:/Gy>
            $<$<NOT:$<CONFIG:Debug>>:/Gw>
            $<$<NOT:$<CONFIG:Debug>>:/guard:cf>
            $<$<NOT:$<CONFIG:Debug>>:/sdl>
        )
        return()
    endif()

    target_compile_options(${target} PRIVATE
        -Wall -Wextra -Wpedantic
        -Wconversion -Wsign-conversion
        -Werror
        -Werror=sign-compare
        -Werror=conversion
        -Werror=sign-conversion
        -Werror=narrowing
        -fstack-protector-strong
    )
    target_link_options(${target} PRIVATE -fstack-protector-strong)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_link_options(${target} PRIVATE -fuse-ld=lld)
    endif()
    if(_sanitize_enabled)
        target_compile_options(${target} PRIVATE
            -fsanitize=address,undefined
            -fno-omit-frame-pointer
            -fno-sanitize-recover=all
        )
        target_link_options(${target} PRIVATE
            -fsanitize=address,undefined
        )
    else()
        target_link_options(${target} PRIVATE
            -Wl,--nxcompat
            -Wl,--dynamicbase
            -Wl,--high-entropy-va
        )
        get_target_property(_uwf_qt_core_type Qt6::Core TYPE)
        if(_uwf_qt_core_type STREQUAL "STATIC_LIBRARY")
            target_link_options(${target} PRIVATE
                -static
                -static-libgcc
                -static-libstdc++
            )
        endif()
    endif()
endfunction()

function(uwf_configure_platform_production_target target)
    if(MSVC)
        set_target_properties(${target} PROPERTIES INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
        target_compile_options(${target} PRIVATE $<$<CONFIG:Release>:/Zi>)
    endif()
endfunction()

function(uwf_configure_platform_application_target target)
    if(MSVC)
        set_target_properties(${target} PROPERTIES
            PDB_NAME "${target}"
            PDB_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
        )
        target_link_options(${target} PRIVATE
            "/MANIFEST:NO"
            "/MANIFESTUAC:NO"
            /DEBUG:FULL
            $<$<NOT:$<CONFIG:Debug>>:/DYNAMICBASE>
            $<$<NOT:$<CONFIG:Debug>>:/HIGHENTROPYVA>
            $<$<NOT:$<CONFIG:Debug>>:/NXCOMPAT>
            $<$<NOT:$<CONFIG:Debug>>:/GUARD:CF>
            $<$<NOT:$<CONFIG:Debug>>:/CETCOMPAT>
            $<$<NOT:$<CONFIG:Debug>>:/OPT:REF>
            $<$<NOT:$<CONFIG:Debug>>:/OPT:ICF>
        )
        get_target_property(_uwf_qt_core_type Qt6::Core TYPE)
        if(_uwf_qt_core_type STREQUAL "STATIC_LIBRARY")
            # Restrict implicit DLL loading to System32 only for static Qt builds;
            # shared Qt deployments place Qt DLLs alongside the executable.
            target_link_options(${target} PRIVATE
                $<$<NOT:$<CONFIG:Debug>>:/DEPENDENTLOADFLAG:0x800>
            )
        endif()
    endif()
endfunction()

function(uwf_configure_platform_preview_target target)
    target_sources(${target} PRIVATE windows/PreviewHost.cpp)
    target_link_libraries(${target} PRIVATE user32 dwmapi)
    if(MSVC)
        target_sources(${target} PRIVATE ApplicationPreview.manifest)
    else()
        target_sources(${target} PRIVATE ApplicationPreview_manifest.rc)
        set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/ApplicationPreview_manifest.rc" PROPERTIES
            OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ApplicationPreview.manifest"
        )
        target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
endfunction()

macro(uwf_add_platform_application)
    include(UwfExecutable)
endmacro()

macro(uwf_add_platform_test_support)
    include("${PROJECT_SOURCE_DIR}/support/tests/support/WindowsSupport.cmake")
endmacro()

macro(uwf_add_platform_test_cases)
    include("${PROJECT_SOURCE_DIR}/support/tests/cases/WindowsCases.cmake")
endmacro()
