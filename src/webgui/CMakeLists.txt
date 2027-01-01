if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.13)
    project(OrcaSlicerWeb LANGUAGES CXX)
endif ()

# Wt's generated package-version file accepts only the exact minor version it
# was built with, so an explicit lower bound rejects newer compatible releases.
find_package(Wt REQUIRED COMPONENTS Wt HTTP)
find_package(Threads REQUIRED)

add_library(orcaslicer_webgui_model STATIC
    model/SessionStore.cpp
    model/SessionStore.hpp
    model/PrintOverrides.cpp
    model/PrintOverrides.hpp
    model/OverrideSetFile.cpp
    model/OverrideSetFile.hpp
    model/CookieCodec.cpp
    model/CookieCodec.hpp
    model/PrinterConnection.cpp
    model/PrinterConnection.hpp
    model/ProfilePersistence.cpp
    model/ProfilePersistence.hpp
    model/WebShortcuts.cpp
    model/WebShortcuts.hpp
    model/SessionOutput.hpp
    model/SessionBackup.cpp
    model/SessionBackup.hpp
    model/ModelTransform.cpp
    model/ModelTransform.hpp
    model/ModelStructure.hpp
    model/NativeSettings.hpp
    model/PlateSettings.hpp
    model/SliceBatchPlan.hpp
    model/ModelCamera.cpp
    model/ModelCamera.hpp
    model/WebPreferences.hpp
    model/Localization.cpp
    model/Localization.hpp
    model/ServerConfig.cpp
    model/ServerConfig.hpp
)
target_include_directories(orcaslicer_webgui_model PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(orcaslicer_webgui_model PUBLIC cxx_std_17)
get_filename_component(_webgui_i18n_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../localization/i18n" ABSOLUTE)
if (EXISTS "${_webgui_i18n_dir}")
    target_compile_definitions(orcaslicer_webgui_model PRIVATE
        ORCA_WEBGUI_I18N_DIR="${_webgui_i18n_dir}"
    )
endif ()

set(_webgui_engine_sources
    engine/NativeEnvironment.hpp
    engine/SliceJob.cpp
    engine/SliceJob.hpp
    engine/SliceViewState.hpp
    engine/SliceEngineInternal.hpp
    engine/ProfileCatalog.hpp
    engine/ProjectFileJob.cpp
    engine/ProjectFileJob.hpp
    engine/ProjectFileInternal.hpp
    engine/ProjectFileViewState.hpp
    engine/ProjectManifest.cpp
    engine/ProjectManifest.hpp
    engine/ModelPreviewJob.cpp
    engine/ModelPreviewJob.hpp
    engine/ModelPreviewInternal.hpp
    engine/ModelPicker.cpp
    engine/ModelPicker.hpp
    engine/ModelExportJob.cpp
    engine/ModelExportJob.hpp
    engine/ModelExportInternal.hpp
    engine/GCodeImportJob.cpp
    engine/GCodeImportJob.hpp
    engine/GCodeImportInternal.hpp
    engine/LayerHeightProfileJob.cpp
    engine/LayerHeightProfileJob.hpp
    engine/LayerHeightProfileInternal.hpp
    engine/AutoOrientJob.cpp
    engine/AutoOrientJob.hpp
    engine/AutoOrientInternal.hpp
    engine/ModelCutJob.cpp
    engine/ModelCutJob.hpp
    engine/ModelCutInternal.hpp
    engine/ModelSimplifyJob.cpp
    engine/ModelSimplifyJob.hpp
    engine/ModelSimplifyInternal.hpp
    engine/ModelBooleanJob.cpp
    engine/ModelBooleanJob.hpp
    engine/ModelBooleanInternal.hpp
    engine/ModelSplitJob.cpp
    engine/ModelSplitJob.hpp
    engine/ModelSplitInternal.hpp
    engine/ModelRepairJob.cpp
    engine/ModelRepairJob.hpp
    engine/ModelRepairInternal.hpp
    engine/ModelArrangeJob.cpp
    engine/ModelArrangeJob.hpp
    engine/ModelArrangeInternal.hpp
    engine/ModelPaintJob.cpp
    engine/ModelPaintJob.hpp
    engine/ModelPaintInternal.hpp
    engine/ModelReplaceJob.cpp
    engine/ModelReplaceJob.hpp
    engine/ModelReplaceInternal.hpp
    engine/TextEmbossJob.cpp
    engine/TextEmbossJob.hpp
    engine/TextEmbossInternal.hpp
    engine/CalibrationJob.cpp
    engine/CalibrationJob.hpp
    engine/CalibrationEngineInternal.hpp
)
if (TARGET libslic3r)
    list(APPEND _webgui_engine_sources
        engine/SliceEngine.cpp
        engine/ProfileBundle.cpp
        engine/ProfileBundleInternal.hpp
        engine/ProfileCatalog.cpp
        engine/ProjectFileEngine.cpp
        engine/ModelPreviewEngine.cpp
        engine/ModelExportEngine.cpp
        engine/ModelTransformEngine.cpp
        engine/ModelTransformEngine.hpp
        engine/NativeEnvironmentEngine.cpp
        engine/ToolpathPreview.cpp
        engine/ToolpathPreview.hpp
        engine/GCodeImportEngine.cpp
        engine/LayerHeightProfileEngine.cpp
        engine/AutoOrientEngine.cpp
        engine/ModelCutEngine.cpp
        engine/ModelSimplifyEngine.cpp
        engine/ModelBooleanEngine.cpp
        engine/ModelSplitEngine.cpp
        engine/ModelRepairEngine.cpp
        engine/ModelArrangeEngine.cpp
        engine/ModelPaintEngine.cpp
        engine/ModelReplaceEngine.cpp
        engine/TextEmbossEngine.cpp
        engine/CalibrationEngine.cpp
    )
else ()
    list(APPEND _webgui_engine_sources
        engine/NativeEnvironmentUnavailable.cpp
        engine/SliceEngineUnavailable.cpp
        engine/ProfileCatalogUnavailable.cpp
        engine/ProjectFileUnavailable.cpp
        engine/ModelPreviewUnavailable.cpp
        engine/ModelExportUnavailable.cpp
        engine/GCodeImportUnavailable.cpp
        engine/LayerHeightProfileUnavailable.cpp
        engine/AutoOrientFallback.cpp
        engine/ModelCutUnavailable.cpp
        engine/ModelSimplifyUnavailable.cpp
        engine/ModelBooleanUnavailable.cpp
        engine/ModelSplitUnavailable.cpp
        engine/ModelRepairUnavailable.cpp
        engine/ModelArrangeUnavailable.cpp
        engine/ModelPaintUnavailable.cpp
        engine/ModelReplaceUnavailable.cpp
        engine/TextEmbossUnavailable.cpp
        engine/CalibrationEngineUnavailable.cpp
    )
endif ()

add_library(orcaslicer_webgui_engine STATIC ${_webgui_engine_sources})
target_include_directories(orcaslicer_webgui_engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(orcaslicer_webgui_engine PUBLIC cxx_std_17)
target_link_libraries(orcaslicer_webgui_engine PUBLIC
    orcaslicer_webgui_model
    Threads::Threads
)
if (TARGET libslic3r)
    target_link_libraries(orcaslicer_webgui_engine PRIVATE libslic3r)
    target_compile_definitions(orcaslicer_webgui_engine PRIVATE
        ORCA_WEBGUI_PROFILE_DIR="${CMAKE_SOURCE_DIR}/resources/profiles"
        ORCA_WEBGUI_FONT_DIR="${CMAKE_SOURCE_DIR}/resources/fonts"
    )
endif ()

if (TARGET libslic3r)
    add_library(orcaslicer_webgui_printers STATIC
        printer/PrinterHostJob.cpp
        printer/PrintHostCompat.cpp
        ${CMAKE_SOURCE_DIR}/src/slic3r/Utils/Http.cpp
        ${CMAKE_SOURCE_DIR}/src/slic3r/Utils/AstroBox.cpp
        ${CMAKE_SOURCE_DIR}/src/slic3r/Utils/Duet.cpp
        ${CMAKE_SOURCE_DIR}/src/slic3r/Utils/ESP3D.cpp
        ${CMAKE_SOURCE_DIR}/src/slic3r/Utils/FlashAir.cpp
        ${CMAKE_SOURCE_DIR}/src/slic3r/Utils/Flashforge.cpp
        ${CMAKE_SOURCE_DIR}/src/slic3r/Utils/Moonraker.cpp
        ${CMAKE_SOURCE_DIR}/src/slic3r/Utils/OctoPrint.cpp
        ${CMAKE_SOURCE_DIR}/src/slic3r/Utils/TCPConsole.cpp
    )
    target_include_directories(orcaslicer_webgui_printers BEFORE PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/printer/compat
    )
    target_include_directories(orcaslicer_webgui_printers PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/slic3r
        ${CMAKE_SOURCE_DIR}/src/slic3r/Utils
    )
    target_compile_features(orcaslicer_webgui_printers PUBLIC cxx_std_17)
    target_link_libraries(orcaslicer_webgui_printers PRIVATE
        orcaslicer_webgui_engine libslic3r libcurl OpenSSL::SSL OpenSSL::Crypto
    )
endif ()

if (TARGET libslic3r)
    add_library(orcaslicer_webgui_mcp STATIC
        mcp/WebSessionRegistry.cpp
        mcp/WebSessionRegistry.hpp
        mcp/WebMcpWorkspace.cpp
        mcp/WebMcpWorkspace.hpp
        mcp/WebMcpServer.cpp
        mcp/WebMcpServer.hpp
    )
    target_include_directories(orcaslicer_webgui_mcp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_include_directories(orcaslicer_webgui_mcp PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_BINARY_DIR}/src/libslic3r
    )
    target_compile_features(orcaslicer_webgui_mcp PUBLIC cxx_std_17)
    target_link_libraries(orcaslicer_webgui_mcp PUBLIC
        orcaslicer_webgui_model
        orcaslicer_webgui_engine
        orcaslicer_webgui_printers
        libslic3r_automation
        libslic3r
        Threads::Threads
    )
endif ()

add_executable(OrcaSlicerWeb
    main.cpp
    ApplicationFrame.cpp
    ApplicationFrame.hpp
    ModelViewport.cpp
    ModelViewport.hpp
    ToolpathViewport.cpp
    ToolpathViewport.hpp
    NativeSettingsEditor.cpp
    Panels.cpp
    Panels.hpp
)
if (NOT TARGET libslic3r)
    target_sources(OrcaSlicerWeb PRIVATE
        mcp/WebSessionRegistry.cpp
        mcp/WebSessionRegistry.hpp
    )
endif ()
if (TARGET libslic3r)
    # libslic3r_cgal uses AABBMesh from libslic3r while libslic3r links
    # libslic3r_cgal. The desktop GUI incidentally pulls AABBMesh before
    # libslic3r_cgal; keep the web executable independent of that link order.
    target_sources(OrcaSlicerWeb PRIVATE ../libslic3r/AABBMesh.cpp)
    target_include_directories(OrcaSlicerWeb PRIVATE ../libslic3r)
else ()
    target_sources(OrcaSlicerWeb PRIVATE printer/PrinterHostUnavailable.cpp)
endif ()
target_include_directories(OrcaSlicerWeb PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(OrcaSlicerWeb PRIVATE cxx_std_17)
target_compile_definitions(OrcaSlicerWeb PRIVATE
    ORCA_WEBGUI_DOCROOT="${CMAKE_CURRENT_SOURCE_DIR}/docroot"
    ORCA_WEBGUI_WT_CONFIG="${CMAKE_CURRENT_SOURCE_DIR}/wt_config.xml"
)
if (EXISTS "${_webgui_i18n_dir}")
    target_compile_definitions(OrcaSlicerWeb PRIVATE
        ORCA_WEBGUI_I18N_DIR="${_webgui_i18n_dir}"
    )
endif ()
get_filename_component(_wt_prefix "${Wt_DIR}/../../.." ABSOLUTE)
set(_wt_resources_dir "${_wt_prefix}/share/Wt/resources")
if (EXISTS "${_wt_resources_dir}")
    target_compile_definitions(OrcaSlicerWeb PRIVATE
        ORCA_WEBGUI_WT_RESOURCES_DIR="${_wt_resources_dir}"
    )
endif ()
target_link_libraries(OrcaSlicerWeb PRIVATE
    orcaslicer_webgui_model
    orcaslicer_webgui_engine
    Wt::Wt
    Wt::HTTP
    Threads::Threads
)
if (TARGET libslic3r)
    target_link_libraries(OrcaSlicerWeb PRIVATE libslic3r nanosvg orcaslicer_webgui_printers orcaslicer_webgui_mcp)
    target_compile_definitions(OrcaSlicerWeb PRIVATE
        ORCA_WEBGUI_HAS_LIBSLIC3R=1
        ORCA_WEBGUI_HAS_MCP=1
        ORCA_WEBGUI_FONT_DIR="${CMAKE_SOURCE_DIR}/resources/fonts"
    )
endif ()

if (CMAKE_CONFIGURATION_TYPES)
    set(_webgui_asset_dir "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/docroot")
else ()
    set(_webgui_asset_dir "${CMAKE_CURRENT_BINARY_DIR}/docroot")
endif ()
set(_webgui_i18n_asset_commands)
if (EXISTS "${_webgui_i18n_dir}")
    list(APPEND _webgui_i18n_asset_commands
        COMMAND ${CMAKE_COMMAND} -E rm -f "${_webgui_asset_dir}/i18n"
        COMMAND ${CMAKE_COMMAND} -E create_symlink "${_webgui_i18n_dir}" "${_webgui_asset_dir}/i18n"
    )
endif ()
add_custom_target(orcaslicer_webgui_assets ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/docroot"
        "${_webgui_asset_dir}"
    ${_webgui_i18n_asset_commands}
    COMMENT "Copying the OrcaSlicer Web assets"
    VERBATIM
)
add_dependencies(OrcaSlicerWeb orcaslicer_webgui_assets)

install(TARGETS OrcaSlicerWeb RUNTIME DESTINATION bin BUNDLE DESTINATION .)
install(DIRECTORY docroot/ DESTINATION share/orcaslicer-web/docroot)
install(FILES wt_config.xml DESTINATION share/orcaslicer-web)
get_filename_component(_webgui_fonts_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../resources/fonts" ABSOLUTE)
if (EXISTS "${_webgui_fonts_dir}")
    install(DIRECTORY "${_webgui_fonts_dir}/" DESTINATION share/orcaslicer-web/fonts)
endif ()
if (EXISTS "${_webgui_i18n_dir}")
    install(DIRECTORY "${_webgui_i18n_dir}/" DESTINATION share/orcaslicer-web/i18n)
endif ()
