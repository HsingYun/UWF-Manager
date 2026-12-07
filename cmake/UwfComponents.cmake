# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 HsingYun (iakext@gmail.com)

include_guard(GLOBAL)

include(UwfSources)
include(UwfTargetOptions)
include(UwfVersion)
uwf_select_platform_adapters()
include(UwfDesign)

# Include the design and control libraries and every component registered below in extraction.
set(UWF_COMPONENT_TARGETS UwfDesign UwfControls)

# QObject implementations include their own moc output so static-library
# consumers do not pull unrelated QObject implementations into the link.
function(uwf_add_component target source_group)
    set(kind STATIC)
    if(ARGC GREATER 2)
        set(kind "${ARGV2}")
    endif()
    add_library(${target} ${kind} ${${source_group}})
    target_include_directories(${target} PUBLIC "${PROJECT_SOURCE_DIR}/src")
    uwf_configure_production_target(${target})
    set(UWF_COMPONENT_TARGETS ${UWF_COMPONENT_TARGETS} ${target} PARENT_SCOPE)
endfunction()

uwf_add_version(UwfVersion)

set(uwf_foundation ${UWF_FOUNDATION_SOURCES} ${uwf_local_time} ${uwf_object_names})
uwf_add_component(UwfFoundation uwf_foundation)
set_target_properties(UwfFoundation PROPERTIES AUTOMOC OFF)
target_link_libraries(UwfFoundation PRIVATE ${uwf_object_name_libraries})

uwf_add_component(UwfDomain UWF_DOMAIN_SOURCES)
set_target_properties(UwfDomain PROPERTIES AUTOMOC OFF)
target_link_libraries(UwfDomain PUBLIC UwfFoundation)

# Only enabled production composition and explicit solver tests build inference.
uwf_add_component(UwfContractSolvers UWF_CONTRACT_SOLVER_SOURCES)
set_target_properties(UwfContractSolvers PROPERTIES AUTOMOC OFF EXCLUDE_FROM_ALL TRUE)
target_link_libraries(UwfContractSolvers PUBLIC UwfDomain)
uwf_add_component(UwfRequestPrecheck UWF_REQUEST_PRECHECK_SOURCES)
set_target_properties(UwfRequestPrecheck PROPERTIES AUTOMOC OFF)
target_link_libraries(UwfRequestPrecheck PUBLIC UwfDomain)
uwf_add_component(UwfSessionComposition UWF_SESSION_COMPOSITION_SOURCES)
set_target_properties(UwfSessionComposition PROPERTIES AUTOMOC OFF)
target_link_libraries(UwfSessionComposition PUBLIC UwfRequestPrecheck)
if(UWF_ENABLE_FAILURE_SOLVER)
    target_link_libraries(UwfSessionComposition PRIVATE UwfContractSolvers)
    target_compile_definitions(UwfSessionComposition PRIVATE UWF_ENABLE_FAILURE_SOLVER)
endif()

uwf_add_component(UwfCompatibilityRuntime UWF_COMPATIBILITY_RUNTIME_SOURCES)
set_target_properties(UwfCompatibilityRuntime PROPERTIES AUTOMOC OFF)
target_link_libraries(UwfCompatibilityRuntime PUBLIC UwfDomain)

set(uwf_application ${UWF_APPLICATION_SOURCES} ${UWF_APPLICATION_CONTRACTS_SOURCES} ${uwf_paths})
uwf_add_component(UwfApplication uwf_application)
target_link_libraries(UwfApplication PUBLIC UwfDomain Qt6::Core PRIVATE UwfVersion)
uwf_add_component(UwfPresentationModels UWF_PRESENTATION_MODELS_SOURCES)

target_link_libraries(UwfPresentationModels PUBLIC Qt6::Core)

uwf_add_component(UwfViewModels UWF_VIEWMODEL_SOURCES)
target_link_libraries(UwfViewModels PUBLIC UwfApplication UwfPresentationModels Qt6::Core)

# Pure acyclic presentation layer DAG:
# UwfDesign -> {UwfControls, UwfViewPlatform} -> UwfAppearance -> UwfDialogs -> UwfOverlayHud -> UwfOverlayPlatform -> UwfViews.
set(uwf_view_platform ${UWF_VIEW_PLATFORM_HEADERS} ${uwf_view_platform_sources})
uwf_add_component(UwfViewPlatform uwf_view_platform)
target_link_libraries(UwfViewPlatform PUBLIC UwfDesign Qt6::Widgets)

uwf_add_component(UwfAppearance UWF_APPEARANCE_SOURCES)
target_link_libraries(UwfAppearance PUBLIC UwfApplication UwfControls UwfViewPlatform)

uwf_add_component(UwfDialogs UWF_DIALOG_SOURCES)
target_link_libraries(UwfDialogs PUBLIC UwfAppearance UwfControls UwfViewPlatform)

uwf_add_component(UwfOverlayHud UWF_OVERLAY_HUD_SOURCES)
target_link_libraries(UwfOverlayHud PUBLIC UwfDialogs UwfAppearance UwfControls UwfViewModels UwfViewPlatform)

set(uwf_overlay_platform ${UWF_OVERLAY_PLATFORM_HEADERS} ${uwf_overlay_platform_sources})
uwf_add_component(UwfOverlayPlatform uwf_overlay_platform)
target_link_libraries(UwfOverlayPlatform
    PUBLIC UwfOverlayHud UwfAppearance UwfControls UwfViewModels UwfViewPlatform
    PRIVATE Qt6::Svg
)

uwf_add_component(UwfViews UWF_VIEW_SOURCES)
target_link_libraries(UwfViews
    PUBLIC UwfDialogs UwfAppearance UwfControls UwfViewModels UwfViewPlatform UwfOverlayPlatform Qt6::Widgets
    PRIVATE UwfVersion
)

uwf_add_component(UwfDesktopComposition UWF_DESKTOP_COMPOSITION_SOURCES)
set_target_properties(UwfDesktopComposition PROPERTIES AUTOMOC OFF)
target_link_libraries(UwfDesktopComposition
    PUBLIC UwfViews
    PRIVATE UwfApplication
)

uwf_add_component(UwfConsolePresentation UWF_CONSOLE_PRESENTATION_SOURCES)
set_target_properties(UwfConsolePresentation PROPERTIES AUTOMOC OFF)
target_link_libraries(UwfConsolePresentation PUBLIC UwfApplication)

uwf_add_platform_components()

# Explicit ownership prevents a moved file from silently becoming dead source,
# or being compiled by two layers. Generated headers are outside src.
function(uwf_verify_component_ownership)
    file(GLOB_RECURSE uwf_production_files CONFIGURE_DEPENDS
        "${PROJECT_SOURCE_DIR}/src/*.h" "${PROJECT_SOURCE_DIR}/src/*.cpp"
    )
    set(uwf_ownership_targets ${UWF_COMPONENT_TARGETS})
    if(TARGET UWF)
        list(APPEND uwf_ownership_targets UWF)
    endif()
    set(_uwf_src_prefix "${PROJECT_SOURCE_DIR}/src/")
    set(uwf_registered_files)
    foreach(target IN LISTS uwf_ownership_targets)
        get_target_property(sources ${target} SOURCES)
        foreach(source IN LISTS sources)
            get_filename_component(absolute "${source}" ABSOLUTE BASE_DIR "${PROJECT_SOURCE_DIR}")
            string(FIND "${absolute}" "${_uwf_src_prefix}" _uwf_src_pos)
            if(_uwf_src_pos EQUAL 0 AND absolute MATCHES "\\.(cpp|h)$")
                if(absolute IN_LIST uwf_registered_files)
                    message(FATAL_ERROR "Production source belongs to multiple components: ${absolute}")
                endif()
                list(APPEND uwf_registered_files "${absolute}")
            endif()
        endforeach()
    endforeach()
    # Inactive platform implementations retain explicit ownership without being built.
    foreach(source IN LISTS uwf_inactive_sources)
        get_filename_component(absolute "${source}" ABSOLUTE BASE_DIR "${PROJECT_SOURCE_DIR}")
        if(absolute IN_LIST uwf_registered_files)
            message(FATAL_ERROR "Production source belongs to multiple components: ${absolute}")
        endif()
        list(APPEND uwf_registered_files "${absolute}")
    endforeach()
    foreach(source IN LISTS uwf_production_files)
        if(NOT source IN_LIST uwf_registered_files)
            message(FATAL_ERROR "Production source has no component: ${source}")
        endif()
    endforeach()
endfunction()

# Verify transitive link independence, including LINK_ONLY generator edges.
# Merely banning a direct solver include would miss an accidental library edge.
function(uwf_assert_link_independence target)
    set(pending "${target}")
    set(visited)
    while(pending)
        list(POP_FRONT pending current)
        if(current IN_LIST visited OR NOT TARGET "${current}")
            continue()
        endif()
        if(current IN_LIST ARGN)
            message(FATAL_ERROR "${target} must not depend on ${current}")
        endif()
        list(APPEND visited "${current}")
        foreach(property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
            get_target_property(links "${current}" "${property}")
            string(REGEX MATCHALL "Uwf[A-Za-z0-9_]+|Qt[0-9]*::[A-Za-z0-9_]+" edges "${links}")
            list(APPEND pending ${edges})
        endforeach()
    endwhile()
    message(STATUS "Link independence checked: ${target}")
endfunction()
function(uwf_assert_backend_independent target)
    uwf_assert_link_independence(${target} UwfContractSolvers UwfRequestPrecheck)
endfunction()
set(uwf_windows_infra_targets UwfWindowsPlatform UwfWindowsUwfBackends UwfWindowsAdapters UwfWindowsInfrastructure)
uwf_assert_link_independence(UwfFoundation UwfDomain UwfApplication UwfViews ${uwf_windows_infra_targets} Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network)
uwf_assert_link_independence(UwfDomain UwfApplication UwfContractSolvers UwfRequestPrecheck UwfViews ${uwf_windows_infra_targets} Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network)
uwf_assert_link_independence(UwfRequestPrecheck UwfContractSolvers UwfApplication UwfViews ${uwf_windows_infra_targets} Qt6::Core Qt6::Widgets Qt6::Gui Qt6::Network)
uwf_assert_link_independence(UwfApplication UwfViews UwfViewModels UwfContractSolvers UwfSessionComposition ${uwf_windows_infra_targets} UwfSystemComposition UwfWindowsDesktopComposition Qt6::Widgets Qt6::Gui Qt6::Network)
uwf_assert_link_independence(UwfConsolePresentation UwfViews UwfViewModels UwfDesign UwfControls UwfViewPlatform UwfAppearance UwfDialogs UwfOverlayHud UwfOverlayPlatform UwfContractSolvers UwfDesktopComposition ${uwf_windows_infra_targets} Qt6::Widgets Qt6::Gui Qt6::Network)
uwf_assert_link_independence(UwfDesign UwfControls UwfPresentationModels UwfFoundation UwfApplication UwfDomain UwfViewPlatform UwfAppearance UwfDialogs UwfOverlayHud UwfOverlayPlatform UwfViews UwfViewModels UwfContractSolvers ${uwf_windows_infra_targets} Qt6::Network)
uwf_assert_link_independence(UwfControls UwfViewPlatform UwfAppearance UwfDialogs UwfOverlayHud UwfOverlayPlatform UwfViews UwfViewModels UwfApplication UwfDomain UwfContractSolvers ${uwf_windows_infra_targets} Qt6::Network)
uwf_assert_link_independence(UwfViewPlatform UwfControls UwfAppearance UwfDialogs UwfOverlayHud UwfOverlayPlatform UwfViews UwfViewModels UwfPresentationModels UwfApplication UwfDomain UwfFoundation UwfContractSolvers ${uwf_windows_infra_targets} Qt6::Network)
uwf_assert_link_independence(UwfAppearance UwfDialogs UwfOverlayHud UwfOverlayPlatform UwfViews UwfViewModels UwfContractSolvers ${uwf_windows_infra_targets} Qt6::Network)
uwf_assert_link_independence(UwfDialogs UwfOverlayHud UwfOverlayPlatform UwfViews UwfViewModels UwfContractSolvers ${uwf_windows_infra_targets} Qt6::Network)
uwf_assert_link_independence(UwfOverlayHud UwfOverlayPlatform UwfViews UwfDesktopComposition UwfContractSolvers ${uwf_windows_infra_targets} Qt6::Network)
uwf_assert_link_independence(UwfOverlayPlatform UwfViews UwfDesktopComposition UwfContractSolvers ${uwf_windows_infra_targets} Qt6::Network)
uwf_assert_link_independence(UwfDesktopComposition UwfContractSolvers ${uwf_windows_infra_targets} UwfSystemComposition UwfWindowsDesktopComposition Qt6::Network)
uwf_assert_backend_independent(UwfCompatibilityRuntime)
foreach(target UwfPresentationModels UwfViewModels UwfDesign UwfControls UwfAppearance UwfDialogs UwfOverlayHud UwfViews)
    get_target_property(direct ${target} LINK_LIBRARIES)
    get_target_property(exported ${target} INTERFACE_LINK_LIBRARIES)
    string(TOLOWER "${direct};${exported}" links)
    if(links MATCHES "(^|[;:])(shell32|user32|dwmapi|shcore)(\\.lib)?([;>]|$)")
        message(FATAL_ERROR "${target} links a native desktop library directly; declare it on UwfViewPlatform or UwfOverlayPlatform")
    endif()
endforeach()
foreach(model UwfPresentationModels UwfViewModels)
    uwf_assert_link_independence(${model} UwfDesign UwfControls UwfViewPlatform UwfAppearance UwfDialogs UwfOverlayHud UwfOverlayPlatform UwfViews Qt6::Widgets Qt6::Gui Qt6::Network)
endforeach()
uwf_assert_link_independence(UwfViews UwfDesktopComposition ${uwf_windows_infra_targets} Qt6::Network)
if(TARGET UwfWindowsPlatform)
    uwf_assert_link_independence(UwfWindowsPlatform UwfDomain UwfApplication UwfCompatibilityRuntime UwfWindowsUwfBackends UwfWindowsAdapters)
endif()
if(TARGET UwfWindowsUwfBackends)
    uwf_assert_link_independence(UwfWindowsUwfBackends UwfApplication UwfWindowsAdapters)
endif()
foreach(backend IN LISTS uwf_platform_backends)
    uwf_assert_link_independence(${backend} UwfContractSolvers UwfRequestPrecheck UwfSessionComposition UwfViews UwfViewModels Qt6::Widgets Qt6::Gui Qt6::Network)
endforeach()

include(UwfResources)
include(UwfTranslations)
if(UWF_BUILD_DESIGN_TOOLS)
    add_subdirectory(support/tools/preview "${PROJECT_BINARY_DIR}/preview")
endif()
