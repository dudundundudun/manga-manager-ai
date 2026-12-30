cmake_minimum_required(VERSION 3.22)
project(MangaManagerAI VERSION 1.8.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)

if(MSVC)
    add_compile_options(/utf-8 /W4 /permissive-)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Svg Network Sql Test ZlibPrivate)
get_filename_component(MMA_QT6_BIN_DIR "${Qt6_DIR}/../../../bin" ABSOLUTE)

# --- Core library (headless, no Widgets dependency — shared with future MCP EXE) ---
add_library(mma_core STATIC
    src/core/version.hpp
    src/core/version.cpp
    src/core/diagnostics.hpp
    src/core/diagnostics.cpp
    src/core/parser.hpp
    src/core/parser.cpp
    src/core/metadata.hpp
    src/core/metadata.cpp
    src/core/json_codec.hpp
    src/core/json_codec.cpp
    src/core/models.hpp
    src/core/models.cpp
    src/core/storage.hpp
    src/core/storage.cpp
    src/core/win_paths.hpp
    src/core/win_paths.cpp
    src/core/zip_reader.hpp
    src/core/zip_reader.cpp
    src/core/windows_archive.hpp
    src/core/windows_archive.cpp
    src/core/zip_writer.hpp
    src/core/zip_writer.cpp
    src/core/scanner.hpp
    src/core/scanner.cpp
    src/core/harvester.hpp
    src/core/harvester.cpp
    src/core/harvester_events.hpp
    src/core/harvester_events.cpp
    src/core/miko_copy.hpp
    src/core/miko_copy.cpp
    src/core/miko_client.hpp
    src/core/miko_client.cpp
    src/core/miko_job.hpp
    src/core/miko_job.cpp
    src/core/miko_private.hpp
    src/core/miko_private.cpp
    src/core/miko_return.hpp
    src/core/miko_return.cpp
    src/core/miko_queue.hpp
    src/core/miko_queue.cpp
    src/core/analysis_queue.hpp
    src/core/analysis_queue.cpp
    src/core/smart_vision.hpp
    src/core/smart_vision.cpp
    src/core/wd_tagger.hpp
    src/core/wd_tagger.cpp
    src/core/style_search.hpp
    src/core/style_search.cpp
    src/core/semantic_search.hpp
    src/core/semantic_search.cpp
    src/core/page_translate.hpp
    src/core/page_translate.cpp
    src/core/region.hpp
    src/core/region.cpp
    src/core/vision_identity.hpp
    src/core/vision_identity.cpp
    src/core/vision.hpp
    src/core/vision.cpp
    src/core/authors.hpp
    src/core/authors.cpp
    src/core/chronology.hpp
    src/core/chronology.cpp
    src/core/planner.hpp
    src/core/planner.cpp
    src/core/catalog.hpp
    src/core/catalog.cpp
    src/core/research.hpp
    src/core/research.cpp
    src/core/search.hpp
    src/core/search.cpp
    src/core/builder.hpp
    src/core/builder.cpp
    src/core/pdf_export.hpp
    src/core/pdf_export.cpp
    src/core/organize.hpp
    src/core/organize.cpp
    src/core/fileops.hpp
    src/core/fileops.cpp
    src/core/duplicates.hpp
    src/core/duplicates.cpp
    src/core/duplicate_cleanup.hpp
    src/core/duplicate_cleanup.cpp
    src/core/jp_authors.hpp
    src/core/jp_authors.cpp
    src/core/image_analysis.hpp
    src/core/image_analysis.cpp
    src/core/visual_similarity.hpp
    src/core/visual_similarity.cpp
    src/core/tag_synonyms.hpp
    src/core/tag_synonyms.cpp
    src/core/search_index.hpp
    src/core/search_index.cpp
    src/core/demo.hpp
    src/core/demo.cpp
    src/core/profile_lock.hpp
    src/core/profile_lock.cpp
    src/core/reading_state.hpp
    src/core/reading_state.cpp
    src/core/relations.hpp
    src/core/relations.cpp
    src/core/online.hpp
    src/core/online.cpp
    src/core/order_verify.hpp
    src/core/order_verify.cpp
    src/core/wiki.hpp
    src/core/wiki.cpp
    src/core/ai_models.hpp
    src/core/ai_models.cpp
    src/core/local_ai.hpp
    src/core/local_ai.cpp
    src/core/agent_cli.hpp
    src/core/agent_cli.cpp
    src/core/ai_cluster.hpp
    src/core/ai_cluster.cpp
    src/core/mcp_server.hpp
    src/core/mcp_server.cpp
    src/core/mcp_clients.hpp
    src/core/mcp_clients.cpp
    src/core/phone_page.hpp
    src/core/phone_qr.hpp
    src/core/phone_qr.cpp
    src/core/phone_opds.hpp
    src/core/phone_opds.cpp
    src/core/phone_transport.hpp
    src/core/phone_transport.cpp
    src/core/phone_session.hpp
    src/core/phone_session.cpp
)
target_include_directories(mma_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(mma_core PUBLIC Qt6::Core Qt6::Gui Qt6::Sql Qt6::Network PRIVATE Qt6::ZlibPrivate)
if(WIN32)
    target_link_libraries(mma_core PRIVATE shell32 advapi32)
endif()

# --- UI library (Qt 6 Widgets + SVG) ---
add_library(mma_ui STATIC
    src/ui/style.hpp
    src/ui/style.cpp
    src/ui/dialogs.hpp
    src/ui/dialogs.cpp
    src/ui/author_dialogs.hpp
    src/ui/author_dialogs.cpp
    src/ui/ai_dialog.hpp
    src/ui/ai_dialog.cpp
    src/ui/ai_identify_dialog.hpp
    src/ui/ai_identify_dialog.cpp
    src/ui/external_ai_dialog.hpp
    src/ui/external_ai_dialog.cpp
    src/ui/settings_dialog.hpp
    src/ui/settings_dialog.cpp
    src/ui/smart_assistant_dialog.hpp
    src/ui/smart_assistant_dialog.cpp
    src/ui/library_view.hpp
    src/ui/library_view.cpp
    src/ui/graph_view.hpp
    src/ui/graph_view.cpp
    src/ui/version_stack.hpp
    src/ui/version_stack.cpp
    src/ui/order_center_dialog.hpp
    src/ui/order_center_dialog.cpp
    src/ui/wd_tagger_dialog.hpp
    src/ui/wd_tagger_dialog.cpp
    src/ui/style_search_dialog.hpp
    src/ui/style_search_dialog.cpp
    src/ui/order_dialog.hpp
    src/ui/order_dialog.cpp
    src/ui/online_dialog.hpp
    src/ui/online_dialog.cpp
    src/ui/organize_dialog.hpp
    src/ui/organize_dialog.cpp
    src/ui/research_dialog.hpp
    src/ui/research_dialog.cpp
    src/ui/builder_view.hpp
    src/ui/builder_view.cpp
    src/ui/phone_dialog.hpp
    src/ui/phone_dialog.cpp
    src/ui/ready_view.hpp
    src/ui/ready_view.cpp
    src/ui/reader_session.hpp
    src/ui/reader_session.cpp
    src/ui/viewer.hpp
    src/ui/viewer.cpp
    src/ui/task_runner.hpp
    src/ui/task_runner.cpp
    src/ui/toast_bar.hpp
    src/ui/toast_bar.cpp
    src/ui/main_window.hpp
    src/ui/main_window.cpp
    src/ui/miko_dialog.hpp
    src/ui/miko_dialog.cpp
    src/ui/analysis_queue.hpp
    src/ui/analysis_queue.cpp
    src/ui/vision_work.hpp
    src/ui/vision_work.cpp
    src/ui/region_dialog.hpp
    src/ui/region_dialog.cpp
    src/ui/page_translate_dialog.hpp
    src/ui/page_translate_dialog.cpp
    src/ui/vision_identity.hpp
    src/ui/vision_identity.cpp
    src/ui/smoke.hpp
    src/ui/smoke.cpp
)
target_include_directories(mma_ui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(mma_ui PUBLIC mma_core Qt6::Gui Qt6::Widgets Qt6::Svg)

# --- Main Windows GUI application ---
add_executable(manga_manager_ai WIN32
    src/app/main.cpp
    src/app/app_icon.rc
)
set_target_properties(manga_manager_ai PROPERTIES OUTPUT_NAME "Manga Manager AI")
target_link_libraries(manga_manager_ai PRIVATE mma_ui)

# --- Standalone headless console MCP server (no Qt6::Widgets dependency) ---
add_executable(manga_manager_mcp
    src/mcp/mcp_main.cpp
    src/mcp/mcp_version.rc
)
set_target_properties(manga_manager_mcp PROPERTIES OUTPUT_NAME "manga-manager-mcp")
target_link_libraries(manga_manager_mcp PRIVATE mma_core)

# --- Tests (CTest) ---
enable_testing()

function(mma_add_test target_name source_file)
    cmake_parse_arguments(ARG "GUI" "" "" ${ARGN})
    add_executable(${target_name} ${source_file})
    if(ARG_GUI)
        target_link_libraries(${target_name} PRIVATE mma_ui Qt6::Test)
    else()
        target_link_libraries(${target_name} PRIVATE mma_core Qt6::Test)
    endif()
    add_test(NAME ${target_name} COMMAND ${target_name})
    set(_env_mods "PATH=path_list_prepend:${MMA_QT6_BIN_DIR}")
    if(ARG_GUI)
        set_tests_properties(${target_name} PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "${_env_mods}"
        )
    else()
        set_tests_properties(${target_name} PROPERTIES
            ENVIRONMENT_MODIFICATION "${_env_mods}"
        )
    endif()
endfunction()

mma_add_test(test_window_smoke tests/test_window_smoke.cpp GUI)
mma_add_test(test_reference_harness tests/test_reference_harness.cpp GUI)
target_compile_definitions(test_reference_harness PRIVATE
    MMA_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
)
mma_add_test(test_diagnostics tests/test_diagnostics.cpp)
target_compile_definitions(test_diagnostics PRIVATE
    MMA_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
)
mma_add_test(test_page_order tests/test_page_order.cpp)
target_compile_definitions(test_page_order PRIVATE
    MMA_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
)
mma_add_test(test_parser tests/test_parser.cpp)
target_compile_definitions(test_parser PRIVATE
    MMA_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
)
mma_add_test(test_metadata tests/test_metadata.cpp)
mma_add_test(test_models_json tests/test_models_json.cpp)
mma_add_test(test_storage_schema tests/test_storage_schema.cpp)
mma_add_test(test_storage_profile tests/test_storage_profile.cpp)
mma_add_test(test_scanner_paths tests/test_scanner_paths.cpp)
mma_add_test(test_scanner_index tests/test_scanner_index.cpp)
target_link_libraries(test_scanner_index PRIVATE Qt6::ZlibPrivate)
target_compile_definitions(test_scanner_index PRIVATE
    MMA_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
)
mma_add_test(test_scanner_rescan tests/test_scanner_rescan.cpp)
target_link_libraries(test_scanner_rescan PRIVATE Qt6::ZlibPrivate)
mma_add_test(test_authors tests/test_authors.cpp)
mma_add_test(test_planner tests/test_planner.cpp)
target_link_libraries(test_planner PRIVATE Qt6::ZlibPrivate)
target_compile_definitions(test_planner PRIVATE
    MMA_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
)
mma_add_test(test_chronology tests/test_chronology.cpp)
mma_add_test(test_research tests/test_research.cpp)
mma_add_test(test_search tests/test_search.cpp)
target_link_libraries(test_search PRIVATE Qt6::ZlibPrivate)
mma_add_test(test_plan_dry_run tests/test_plan_dry_run.cpp)
mma_add_test(test_duplicates tests/test_duplicates.cpp)
target_link_libraries(test_duplicates PRIVATE Qt6::ZlibPrivate)
mma_add_test(test_jp_authors tests/test_jp_authors.cpp)
mma_add_test(test_image_analysis tests/test_image_analysis.cpp)
target_link_libraries(test_image_analysis PRIVATE Qt6::ZlibPrivate)
mma_add_test(test_visual_similarity tests/test_visual_similarity.cpp)
target_link_libraries(test_visual_similarity PRIVATE Qt6::ZlibPrivate)
mma_add_test(test_tag_synonyms tests/test_tag_synonyms.cpp)
mma_add_test(test_search_fts5 tests/test_search_fts5.cpp)
mma_add_test(test_shell_d01 tests/test_shell_d01.cpp GUI)
mma_add_test(test_tasks_d02 tests/test_tasks_d02.cpp GUI)
mma_add_test(test_library_settings_d03 tests/test_library_settings_d03.cpp GUI)
mma_add_test(test_author_ui_d04 tests/test_author_ui_d04.cpp GUI)
mma_add_test(test_viewer_d05 tests/test_viewer_d05.cpp GUI)
target_link_libraries(test_viewer_d05 PRIVATE Qt6::ZlibPrivate)
mma_add_test(test_viewer_controls_d06 tests/test_viewer_controls_d06.cpp GUI)
mma_add_test(test_builder_queue_d07 tests/test_builder_queue_d07.cpp GUI)
mma_add_test(test_reading_state_d08 tests/test_reading_state_d08.cpp GUI)
mma_add_test(test_viewer_spread_d09 tests/test_viewer_spread_d09.cpp GUI)
mma_add_test(test_viewer_webtoon_d10 tests/test_viewer_webtoon_d10.cpp GUI)
mma_add_test(test_library_ux_d11 tests/test_library_ux_d11.cpp GUI)
mma_add_test(test_version_stack_d12 tests/test_version_stack_d12.cpp GUI)
mma_add_test(test_order_center_d13 tests/test_order_center_d13.cpp GUI)
mma_add_test(test_smart_shelves_d14 tests/test_smart_shelves_d14.cpp GUI)
mma_add_test(test_drag_drop_d15 tests/test_drag_drop_d15.cpp GUI)
mma_add_test(test_auto_assemble_d16 tests/test_auto_assemble_d16.cpp GUI)
mma_add_test(test_builder_verify_e01 tests/test_builder_verify_e01.cpp)
target_link_libraries(test_builder_verify_e01 PRIVATE Qt6::ZlibPrivate)
mma_add_test(test_builder_copy_e02 tests/test_builder_copy_e02.cpp)
target_link_libraries(test_builder_copy_e02 PRIVATE Qt6::ZlibPrivate)
mma_add_test(test_builder_archive_e03 tests/test_builder_archive_e03.cpp)
target_link_libraries(test_builder_archive_e03 PRIVATE Qt6::ZlibPrivate)
mma_add_test(test_builder_publish_e04 tests/test_builder_publish_e04.cpp)
target_link_libraries(test_builder_publish_e04 PRIVATE Qt6::ZlibPrivate)
mma_add_test(test_builder_recovery_e05 tests/test_builder_recovery_e05.cpp)
target_link_libraries(test_builder_recovery_e05 PRIVATE Qt6::ZlibPrivate)
mma_add_test(test_ready_confirm_e06 tests/test_ready_confirm_e06.cpp GUI)
mma_add_test(test_organize_e07 tests/test_organize_e07.cpp GUI)
mma_add_test(test_fileops_e08 tests/test_fileops_e08.cpp GUI)
mma_add_test(test_smoke_e09 tests/test_smoke_e09.cpp GUI)
target_compile_definitions(test_smoke_e09 PRIVATE
    MMA_APP_EXE="$<TARGET_FILE:manga_manager_ai>"
)
mma_add_test(test_duplicate_cleanup_e10 tests/test_duplicate_cleanup_e10.cpp GUI)
mma_add_test(test_ready_reader_e11 tests/test_ready_reader_e11.cpp GUI)
mma_add_test(test_comicinfo_export_e12 tests/test_comicinfo_export_e12.cpp GUI)
mma_add_test(test_relations_f01 tests/test_relations_f01.cpp)
mma_add_test(test_graph_view_f02 tests/test_graph_view_f02.cpp GUI)
mma_add_test(test_online_net_f03 tests/test_online_net_f03.cpp GUI)
mma_add_test(test_online_search_f04 tests/test_online_search_f04.cpp GUI)
mma_add_test(test_online_catalogs_f05 tests/test_online_catalogs_f05.cpp)
mma_add_test(test_online_library_f06 tests/test_online_library_f06.cpp GUI)
mma_add_test(test_order_verify_f07 tests/test_order_verify_f07.cpp GUI)
mma_add_test(test_catalog_filter_f08 tests/test_catalog_filter_f08.cpp GUI)
mma_add_test(test_graph_link_drag_f09 tests/test_graph_link_drag_f09.cpp GUI)
mma_add_test(test_ai_models_g01 tests/test_ai_models_g01.cpp)
mma_add_test(test_local_ai_g02 tests/test_local_ai_g02.cpp)
mma_add_test(test_ai_cluster_http_g03 tests/test_ai_cluster_http_g03.cpp)
mma_add_test(test_ai_cloud_g04 tests/test_ai_cloud_g04.cpp)
mma_add_test(test_agent_cli_g05 tests/test_agent_cli_g05.cpp)
mma_add_test(test_ai_research_g06 tests/test_ai_research_g06.cpp)
mma_add_test(test_ai_dialogs_g07 tests/test_ai_dialogs_g07.cpp GUI)
mma_add_test(test_external_ai_graph_g08 tests/test_external_ai_graph_g08.cpp GUI)
mma_add_test(test_mcp_server_g09 tests/test_mcp_server_g09.cpp)
target_compile_definitions(test_mcp_server_g09 PRIVATE
    MMA_MCP_EXE="$<TARGET_FILE:manga_manager_mcp>"
    MMA_APP_EXE="$<TARGET_FILE:manga_manager_ai>"
)
mma_add_test(test_mcp_tools_g10 tests/test_mcp_tools_g10.cpp GUI)
target_compile_definitions(test_mcp_tools_g10 PRIVATE
    MMA_MCP_EXE="$<TARGET_FILE:manga_manager_mcp>"
)
mma_add_test(test_mcp_clients_g11 tests/test_mcp_clients_g11.cpp GUI)
target_compile_definitions(test_mcp_clients_g11 PRIVATE
    MMA_MCP_EXE="$<TARGET_FILE:manga_manager_mcp>"
)
mma_add_test(test_settings_modes_g12 tests/test_settings_modes_g12.cpp GUI)
mma_add_test(test_smart_assistant_g13 tests/test_smart_assistant_g13.cpp GUI)
mma_add_test(test_release_gaps_h01 tests/test_release_gaps_h01.cpp GUI)
target_link_libraries(test_release_gaps_h01 PRIVATE Qt6::ZlibPrivate)
target_compile_definitions(test_release_gaps_h01 PRIVATE
    MMA_APP_EXE="$<TARGET_FILE:manga_manager_ai>"
    MMA_MCP_EXE="$<TARGET_FILE:manga_manager_mcp>"
)
mma_add_test(test_migration_rollback_h03 tests/test_migration_rollback_h03.cpp GUI)
mma_add_test(test_packaging_h04 tests/test_packaging_h04.cpp GUI)
if(WIN32)
    target_link_libraries(test_packaging_h04 PRIVATE shell32 user32)
endif()
target_compile_definitions(test_packaging_h04 PRIVATE
    MMA_APP_EXE="$<TARGET_FILE:manga_manager_ai>"
    MMA_MCP_EXE="$<TARGET_FILE:manga_manager_mcp>"
    MMA_QT6_BIN_DIR="${MMA_QT6_BIN_DIR}"
)
mma_add_test(test_smoke_model_h05 tests/test_smoke_model_h05.cpp)
target_compile_definitions(test_smoke_model_h05 PRIVATE
    MMA_APP_EXE="$<TARGET_FILE:manga_manager_ai>"
    MMA_QT6_BIN_DIR="${MMA_QT6_BIN_DIR}"
)

mma_add_test(test_harvester_i01 tests/test_harvester_i01.cpp GUI)

mma_add_test(test_import_i02 tests/test_import_i02.cpp GUI)

mma_add_test(test_events_i03 tests/test_events_i03.cpp)

mma_add_test(test_miko_copy_i04 tests/test_miko_copy_i04.cpp GUI)

mma_add_test(test_miko_open_i05 tests/test_miko_open_i05.cpp GUI)

mma_add_test(test_miko_job_i06 tests/test_miko_job_i06.cpp GUI)

mma_add_test(test_miko_return_i07 tests/test_miko_return_i07.cpp GUI)

mma_add_test(test_miko_private_i08 tests/test_miko_private_i08.cpp)

mma_add_test(test_miko_queue_i09 tests/test_miko_queue_i09.cpp GUI)

mma_add_test(test_vision_j01 tests/test_vision_j01.cpp GUI)

mma_add_test(test_cover_j02 tests/test_cover_j02.cpp GUI)

mma_add_test(test_region_j03 tests/test_region_j03.cpp GUI)

mma_add_test(test_analysis_j04 tests/test_analysis_j04.cpp GUI)

add_library(mock_onnxruntime_j05 MODULE tests/mock_onnxruntime_j05.cpp)
mma_add_test(test_smart_vision_j05 tests/test_smart_vision_j05.cpp GUI)
add_dependencies(test_smart_vision_j05 manga_manager_ai mock_onnxruntime_j05)
target_compile_definitions(test_smart_vision_j05 PRIVATE
    MMA_APP_EXE="$<TARGET_FILE:manga_manager_ai>"
    MMA_MOCK_ORT_DLL="$<TARGET_FILE:mock_onnxruntime_j05>"
    MMA_QT6_BIN_DIR="${MMA_QT6_BIN_DIR}"
)

mma_add_test(test_wd_tagger_j06 tests/test_wd_tagger_j06.cpp GUI)
add_dependencies(test_wd_tagger_j06 mock_onnxruntime_j05)
target_compile_definitions(test_wd_tagger_j06 PRIVATE
    MMA_MOCK_ORT_DLL="$<TARGET_FILE:mock_onnxruntime_j05>"
)

mma_add_test(test_style_search_j07 tests/test_style_search_j07.cpp GUI)
add_dependencies(test_style_search_j07 mock_onnxruntime_j05)
target_compile_definitions(test_style_search_j07 PRIVATE
    MMA_MOCK_ORT_DLL="$<TARGET_FILE:mock_onnxruntime_j05>"
)

mma_add_test(test_semantic_search_j08 tests/test_semantic_search_j08.cpp GUI)
add_dependencies(test_semantic_search_j08 mock_onnxruntime_j05)
target_compile_definitions(test_semantic_search_j08 PRIVATE
    MMA_MOCK_ORT_DLL="$<TARGET_FILE:mock_onnxruntime_j05>"
)

mma_add_test(test_page_translate_j09 tests/test_page_translate_j09.cpp GUI)
add_dependencies(test_page_translate_j09 mock_onnxruntime_j05)
target_compile_definitions(test_page_translate_j09 PRIVATE
    MMA_MOCK_ORT_DLL="$<TARGET_FILE:mock_onnxruntime_j05>"
)

mma_add_test(test_cbz_only_k01 tests/test_cbz_only_k01.cpp GUI)
mma_add_test(test_pdf_export_k02 tests/test_pdf_export_k02.cpp GUI)
mma_add_test(test_archives_k03 tests/test_archives_k03.cpp GUI)
mma_add_test(test_formats_k04 tests/test_formats_k04.cpp GUI)
mma_add_test(test_phone_qr_l01 tests/test_phone_qr_l01.cpp)
mma_add_test(test_phone_l01 tests/test_phone_l01.cpp GUI)
mma_add_test(test_phone_l02 tests/test_phone_l02.cpp GUI)
mma_add_test(test_phone_l03 tests/test_phone_l03.cpp GUI)
mma_add_test(test_release_l04 tests/test_release_l04.cpp GUI)
add_dependencies(test_release_l04 manga_manager_ai manga_manager_mcp mock_onnxruntime_j05)
target_compile_definitions(test_release_l04 PRIVATE
    MMA_APP_EXE="$<TARGET_FILE:manga_manager_ai>"
    MMA_MCP_EXE="$<TARGET_FILE:manga_manager_mcp>"
    MMA_MOCK_ORT_DLL="$<TARGET_FILE:mock_onnxruntime_j05>"
    MMA_QT6_BIN_DIR="${MMA_QT6_BIN_DIR}"
)

# Standalone Release benchmark harness (H02 — run manually on 50,000 PNGs)
add_executable(bench_h02 tests/bench_h02.cpp)
target_link_libraries(bench_h02 PRIVATE mma_ui Qt6::ZlibPrivate)
if(WIN32)
    target_link_libraries(bench_h02 PRIVATE psapi)
endif()
