# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 HsingYun (iakext@gmail.com)
include(UwfSimulationSupport)

qt_add_executable(UwfDesignPreview DesignPreview.cpp)
set_target_properties(UwfDesignPreview PROPERTIES AUTOMOC OFF)
target_link_libraries(UwfDesignPreview PRIVATE UwfControls)
uwf_assert_link_independence(UwfDesignPreview UwfApplication UwfDomain UwfViews UwfViewModels UwfContractSolvers UwfWindowsPlatform UwfWindowsUwfBackends UwfWindowsAdapters UwfWindowsInfrastructure)
uwf_configure_cpp_target(UwfDesignPreview)

qt_add_executable(UwfApplicationPreview
        ApplicationPreview.cpp
        PreviewDesktopPorts.cpp
        PreviewFileSystem.cpp
        PreviewFileSystem.h
        PreviewRegistry.cpp
        PreviewRegistry.h
        PreviewFixtures.h
        PreviewHost.h
)
set_target_properties(UwfApplicationPreview PROPERTIES AUTOMOC OFF)
uwf_configure_platform_preview_target(UwfApplicationPreview)

target_link_libraries(UwfApplicationPreview PRIVATE UwfDesktopComposition UwfSimulationApplication)
uwf_assert_link_independence(UwfApplicationPreview UwfWindowsDesktopComposition UwfSystemComposition UwfWindowsPlatform UwfWindowsUwfBackends UwfWindowsAdapters UwfWindowsInfrastructure)
uwf_configure_cpp_target(UwfApplicationPreview)
uwf_add_resources(UwfApplicationPreview)
uwf_add_translations(UwfApplicationPreview)
