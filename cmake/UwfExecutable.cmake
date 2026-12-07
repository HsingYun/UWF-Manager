# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 HsingYun (iakext@gmail.com)

include_guard(GLOBAL)

include(UwfArtifacts)
include(UwfResources)
include(UwfTranslations)

qt_add_executable(UWF WIN32 main.cpp ${UWF_ENTRY_COMPOSITION_SOURCES})
set_target_properties(UWF PROPERTIES AUTOMOC OFF)
target_include_directories(UWF PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(UWF PRIVATE
    UwfWindowsDesktopComposition UwfConsolePresentation UwfSystemComposition UwfWindowsInfrastructure UwfVersion Qt6::Widgets user32
)
target_sources(UWF PRIVATE "${PROJECT_SOURCE_DIR}/resources/app.rc")
get_target_property(uwf_app_version_header UwfVersion INTERFACE_UWF_VERSION_HEADER)
set_source_files_properties("${PROJECT_SOURCE_DIR}/resources/app.rc" PROPERTIES
    OBJECT_DEPENDS "${uwf_app_version_header}"
)
if(MSVC)
    target_sources(UWF PRIVATE "${PROJECT_SOURCE_DIR}/resources/app.manifest")
else()
    target_sources(UWF PRIVATE "${PROJECT_SOURCE_DIR}/resources/app_manifest.rc")
    set_source_files_properties("${PROJECT_SOURCE_DIR}/resources/app_manifest.rc" PROPERTIES
        OBJECT_DEPENDS "${PROJECT_SOURCE_DIR}/resources/app.manifest"
    )
endif()
uwf_configure_application_target(UWF)
uwf_add_resources(UWF)
uwf_add_translations(UWF)

qt_add_lupdate(
    SOURCE_TARGETS UWF ${UWF_COMPONENT_TARGETS}
    SOURCES "${PROJECT_SOURCE_DIR}/support/tools/preview/ApplicationPreview.cpp"
    PLURALS_TS_FILE "${UWF_APP_I18N_PLURALS_TS_FILE}"
    TS_FILES ${UWF_APP_I18N_TS_FILES}
    OPTIONS -no-obsolete -locations none
)

# Keep the production Qt plugin set explicit for static builds.
qt_import_plugins(UWF NO_DEFAULT
    INCLUDE_BY_TYPE platforms Qt6::QWindowsIntegrationPlugin
    INCLUDE_BY_TYPE styles Qt6::QModernWindowsStylePlugin
    INCLUDE_BY_TYPE iconengines Qt6::QSvgIconPlugin
    INCLUDE_BY_TYPE imageformats Qt6::QSvgPlugin
)
uwf_add_versioned_artifacts(UWF UwfVersion)
uwf_assert_link_independence(UWF Qt6::Network)
if(NOT UWF_ENABLE_FAILURE_SOLVER)
    uwf_assert_link_independence(UWF UwfContractSolvers)
endif()
