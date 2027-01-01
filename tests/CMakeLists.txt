include(CMakeParseArguments)

function(openscp_add_test TARGET_NAME)
    set(options CUSTOM_MAIN)
    set(one_value_args SKIP_RETURN_CODE)
    set(multi_value_args SOURCES INCLUDE_DIRECTORIES LINK_LIBRARIES LABELS)
    cmake_parse_arguments(TEST
        "${options}"
        "${one_value_args}"
        "${multi_value_args}"
        ${ARGN}
    )

    if(TEST_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR
            "openscp_add_test(${TARGET_NAME}) received unknown arguments: "
            "${TEST_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT TEST_SOURCES)
        message(FATAL_ERROR
            "openscp_add_test(${TARGET_NAME}) requires at least one source")
    endif()

    add_executable(${TARGET_NAME} ${TEST_SOURCES})
    if(TEST_INCLUDE_DIRECTORIES)
        target_include_directories(${TARGET_NAME} PRIVATE
            ${TEST_INCLUDE_DIRECTORIES})
    endif()
    if(TEST_LINK_LIBRARIES)
        target_link_libraries(${TARGET_NAME} PRIVATE ${TEST_LINK_LIBRARIES})
    endif()

    add_test(NAME ${TARGET_NAME} COMMAND ${TARGET_NAME})
    # A hung test fails after ten minutes instead of CTest's default 25,
    # which sanitizer runs still stay well within. Tests may set their own.
    set_tests_properties(${TARGET_NAME} PROPERTIES TIMEOUT 600)
    if(WIN32)
        # Windows finds the DLLs of a Qt installation only through PATH.
        set_tests_properties(${TARGET_NAME} PROPERTIES
            ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    if(TEST_LABELS)
        set_tests_properties(${TARGET_NAME} PROPERTIES LABELS "${TEST_LABELS}")
    else()
        set_tests_properties(${TARGET_NAME} PROPERTIES LABELS "unit")
    endif()
    if("integration" IN_LIST TEST_LABELS)
        # They share the test servers, so they take turns.
        set_tests_properties(${TARGET_NAME} PROPERTIES
            RESOURCE_LOCK openscp_test_servers)
    endif()
    if(DEFINED TEST_SKIP_RETURN_CODE AND
       NOT "${TEST_SKIP_RETURN_CODE}" STREQUAL "")
        set_tests_properties(${TARGET_NAME} PROPERTIES
            SKIP_RETURN_CODE "${TEST_SKIP_RETURN_CODE}")
    endif()

    set_property(GLOBAL APPEND PROPERTY OPENSCP_TEST_BINARY_TARGETS
        ${TARGET_NAME})
    foreach(TEST_SOURCE IN LISTS TEST_SOURCES)
        get_filename_component(TEST_SOURCE_ABSOLUTE "${TEST_SOURCE}" ABSOLUTE
            BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
        if(TEST_SOURCE_ABSOLUTE MATCHES "_tests\\.cpp$")
            set_property(GLOBAL APPEND PROPERTY OPENSCP_REGISTERED_TEST_SOURCES
                "${TEST_SOURCE_ABSOLUTE}")
            if(NOT TEST_CUSTOM_MAIN)
                set_property(GLOBAL APPEND PROPERTY OPENSCP_HARNESS_TEST_SOURCES
                    "${TEST_SOURCE_ABSOLUTE}")
            endif()
        endif()
    endforeach()
endfunction()

openscp_add_test(openscp_core_tests
    SOURCES core_mock_tests.cpp
    INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/core/src
    LINK_LIBRARIES openscp_core
)
if(WIN32)
    # CommandLineToArgvW reads back the jump tunnel's command line.
    target_link_libraries(openscp_core_tests PRIVATE Shell32)
endif()

get_target_property(OPENSCP_CORE_HAS_CURL_FTP
    openscp_core OPENSCP_HAS_CURL_FTP)
get_target_property(OPENSCP_CORE_HAS_CURL_WEBDAV
    openscp_core OPENSCP_HAS_CURL_WEBDAV)
if(OPENSCP_CORE_HAS_CURL_FTP OR OPENSCP_CORE_HAS_CURL_WEBDAV)
    # Tests that include the curl backends' headers or call curl need its
    # include paths and, for a static curl as on Windows, its definitions.
    find_package(CURL REQUIRED)
    target_link_libraries(openscp_core_tests PRIVATE CURL::libcurl)
endif()

foreach(TEST_COMPONENT IN ITEMS
        transfer_manager
        remote_operation_controller
        remote_model
        saved_sites_persistence
        site_credential_repository
        navigation_scope
        navigation_store
        pane_controller
        remote_action_controller
        session_controller
        connection_coordinators
        transfer_ui_controller
        terminal_command_builder
        sync_coordinator
        local_tree_discovery
        update
        remote_tree_walker
        single_instance)
    openscp_add_test(openscp_${TEST_COMPONENT}_tests
        SOURCES ${TEST_COMPONENT}_tests.cpp
        LINK_LIBRARIES openscp_ui_logic
    )
endforeach()
target_link_libraries(openscp_update_tests PRIVATE OpenSSL::Crypto)

if(WIN32)
    # Stands in for ssh.exe, sftp.exe and the update setup in the tests that
    # check how OpenSCP starts them, and for the ssh.exe of a jump tunnel.
    add_executable(openscp_argv_probe argv_probe.cpp)
    foreach(PROBE_USER IN ITEMS
            openscp_core_tests
            openscp_terminal_command_builder_tests
            openscp_update_tests)
        add_dependencies(${PROBE_USER} openscp_argv_probe)
        target_compile_definitions(${PROBE_USER} PRIVATE
            "OPENSCP_ARGV_PROBE=\"$<TARGET_FILE:openscp_argv_probe>\"")
    endforeach()
endif()

# These tests intentionally exercise the test-only mock implementation.
target_include_directories(openscp_transfer_manager_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/core/src)
target_include_directories(openscp_sync_coordinator_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/core/src)
target_include_directories(openscp_remote_tree_walker_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/core/src)
target_include_directories(openscp_pane_controller_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/core/src)
target_include_directories(openscp_remote_action_controller_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/core/src)

openscp_add_test(openscp_platform_path_actions_tests
    SOURCES platform_path_actions_tests.cpp
    LINK_LIBRARIES openscp_ui_widgets
)

openscp_add_test(openscp_ui_utilities_tests
    SOURCES ui_utilities_tests.cpp
    LINK_LIBRARIES openscp_ui_logic
)
# The catalogs, so that a test can check what each language shows.
qt_add_translation(OPENSCP_TEST_QM_FILES
    ${CMAKE_SOURCE_DIR}/translations/openscp_de.ts
    ${CMAKE_SOURCE_DIR}/translations/openscp_en.ts
    ${CMAKE_SOURCE_DIR}/translations/openscp_es.ts
    ${CMAKE_SOURCE_DIR}/translations/openscp_fr.ts
    ${CMAKE_SOURCE_DIR}/translations/openscp_pt.ts
)
foreach(qm ${OPENSCP_TEST_QM_FILES})
    get_filename_component(_qm_name "${qm}" NAME)
    set_source_files_properties(${qm} PROPERTIES QT_RESOURCE_ALIAS "${_qm_name}")
endforeach()
qt_add_resources(openscp_ui_utilities_tests test_i18n
    PREFIX "/i18n"
    FILES ${OPENSCP_TEST_QM_FILES}
)

# Only demo builds compile the sample data into the application.
openscp_add_test(openscp_demo_data_tests
    SOURCES demo_data_tests.cpp ${CMAKE_SOURCE_DIR}/ui/logic/demo/DemoData.cpp
    LINK_LIBRARIES openscp_ui_logic
)

openscp_add_test(openscp_app_icon_tests
    SOURCES app_icon_tests.cpp
    LINK_LIBRARIES openscp_ui_widgets
)

openscp_add_test(openscp_app_style_tests
    SOURCES app_style_tests.cpp
    LINK_LIBRARIES openscp_ui_widgets
)

openscp_add_test(openscp_site_manager_dialog_tests
    SOURCES site_manager_dialog_tests.cpp
    LINK_LIBRARIES openscp_ui_widgets
)
openscp_add_test(openscp_connection_dialog_tests
    SOURCES connection_dialog_tests.cpp
    LINK_LIBRARIES openscp_ui_widgets
)
openscp_add_test(openscp_authentication_input_tests
    SOURCES authentication_input_tests.cpp
    LINK_LIBRARIES openscp_ui_widgets
)
set_tests_properties(openscp_authentication_input_tests PROPERTIES TIMEOUT 30)
openscp_add_test(openscp_accessibility_widget_tests
    SOURCES accessibility_widget_tests.cpp
    LINK_LIBRARIES openscp_ui_widgets
)
openscp_add_test(openscp_transfer_queue_dialog_tests
    SOURCES transfer_queue_dialog_tests.cpp
    INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/core/src
    LINK_LIBRARIES openscp_ui_widgets
)
openscp_add_test(openscp_transfer_strip_tests
    SOURCES transfer_strip_tests.cpp
    LINK_LIBRARIES openscp_ui_widgets
)
openscp_add_test(openscp_sync_dialog_tests
    SOURCES sync_dialog_tests.cpp
    LINK_LIBRARIES openscp_ui_widgets
)
openscp_add_test(openscp_places_dialogs_tests
    SOURCES places_dialogs_tests.cpp
    LINK_LIBRARIES openscp_ui_widgets
)
openscp_add_test(openscp_main_window_navigation_tests
    SOURCES main_window_navigation_tests.cpp
    LINK_LIBRARIES openscp_main_window
)
target_include_directories(openscp_main_window_navigation_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/core/src)
set_tests_properties(openscp_main_window_navigation_tests PROPERTIES TIMEOUT 60)
# On a real screen macOS shows message boxes as alerts of its own, which a test
# cannot answer, and gives the keyboard to one window at a time.
if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Windows|Darwin)$")
    set(OPENSCP_OFFSCREEN_ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        # On Windows the offscreen platform reads fonts from a folder, not
        # from the system, and lays text out with no width without them.
        file(TO_CMAKE_PATH "$ENV{WINDIR}/Fonts" OPENSCP_WINDOWS_FONT_DIR)
        list(APPEND OPENSCP_OFFSCREEN_ENVIRONMENT
            "QT_QPA_FONTDIR=${OPENSCP_WINDOWS_FONT_DIR}")
    endif()
    set_tests_properties(
        openscp_pane_controller_tests
        openscp_remote_action_controller_tests
        openscp_app_icon_tests
        openscp_site_manager_dialog_tests
        openscp_connection_dialog_tests
        openscp_authentication_input_tests
        openscp_accessibility_widget_tests
        openscp_transfer_queue_dialog_tests
        openscp_transfer_strip_tests
        openscp_sync_dialog_tests
        openscp_places_dialogs_tests
        openscp_main_window_navigation_tests
        PROPERTIES
        ENVIRONMENT "${OPENSCP_OFFSCREEN_ENVIRONMENT}")
    # Only the real platform draws the controls of macOS that this one checks.
    if(NOT APPLE)
        set_tests_properties(openscp_app_style_tests PROPERTIES
            ENVIRONMENT "${OPENSCP_OFFSCREEN_ENVIRONMENT}")
    endif()
endif()

openscp_add_test(openscp_sync_comparison_tests
    SOURCES sync_comparison_tests.cpp
    LINK_LIBRARIES openscp_sync_logic
)

openscp_add_test(openscp_path_navigation_model_tests
    SOURCES path_navigation_model_tests.cpp
    LINK_LIBRARIES openscp_ui_logic
)

openscp_add_test(openscp_sftp_integration_tests
    CUSTOM_MAIN
    SOURCES libssh2_integration_tests.cpp
    INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/core/src
    LINK_LIBRARIES openscp_core
    LABELS integration sftp
    SKIP_RETURN_CODE 77
)

openscp_add_test(openscp_scp_integration_tests
    CUSTOM_MAIN
    SOURCES libssh2_scp_integration_tests.cpp
    INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/core/src
    LINK_LIBRARIES openscp_core
    LABELS integration scp
    SKIP_RETURN_CODE 77
)

if(OPENSCP_CORE_HAS_CURL_FTP)
    openscp_add_test(openscp_ftp_integration_tests
        CUSTOM_MAIN
        SOURCES curl_ftp_integration_tests.cpp
        INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/core/include
        LINK_LIBRARIES openscp_core
        LABELS integration ftp
        SKIP_RETURN_CODE 77
    )
    openscp_add_test(openscp_ftps_integration_tests
        CUSTOM_MAIN
        SOURCES curl_ftps_integration_tests.cpp
        INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/core/include
        LINK_LIBRARIES openscp_core
        LABELS integration ftps
        SKIP_RETURN_CODE 77
    )
else()
    message(STATUS
        "OpenSCP tests: skipping FTP/FTPS integration tests "
        "(FTP/FTPS backend disabled)")
    set_property(GLOBAL APPEND PROPERTY OPENSCP_REGISTERED_TEST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/curl_ftp_integration_tests.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/curl_ftps_integration_tests.cpp")
endif()

if(OPENSCP_CORE_HAS_CURL_FTP OR OPENSCP_CORE_HAS_CURL_WEBDAV)
    openscp_add_test(openscp_curl_backend_common_tests
        SOURCES curl_backend_common_tests.cpp
        INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/core/src
        LINK_LIBRARIES openscp_core
    )
    # The TLS key probe tests run a loopback TLS server.
    find_package(OpenSSL REQUIRED COMPONENTS SSL Crypto)
    target_link_libraries(openscp_curl_backend_common_tests
        PRIVATE CURL::libcurl OpenSSL::SSL OpenSSL::Crypto)
    openscp_add_test(openscp_curl_listing_parser_tests
        SOURCES curl_listing_parser_tests.cpp
        INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/core/src
        LINK_LIBRARIES openscp_core
    )
else()
    set_property(GLOBAL APPEND PROPERTY OPENSCP_REGISTERED_TEST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/curl_backend_common_tests.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/curl_listing_parser_tests.cpp")
endif()

if(OPENSCP_CORE_HAS_CURL_WEBDAV)
    openscp_add_test(openscp_webdav_integration_tests
        CUSTOM_MAIN
        SOURCES curl_webdav_integration_tests.cpp
        INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/core/include
        LINK_LIBRARIES openscp_core
        LABELS integration webdav
        SKIP_RETURN_CODE 77
    )
else()
    message(STATUS
        "OpenSCP tests: skipping WebDAV integration tests "
        "(WebDAV backend disabled)")
    set_property(GLOBAL APPEND PROPERTY OPENSCP_REGISTERED_TEST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/curl_webdav_integration_tests.cpp")
endif()

# A new test source must be registered above. CONFIGURE_DEPENDS makes CMake
# re-run this audit automatically when a *_tests.cpp file is added.
file(GLOB OPENSCP_DISCOVERED_TEST_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/*_tests.cpp")
get_property(OPENSCP_REGISTERED_TEST_SOURCES GLOBAL PROPERTY
    OPENSCP_REGISTERED_TEST_SOURCES)
list(REMOVE_DUPLICATES OPENSCP_REGISTERED_TEST_SOURCES)
foreach(TEST_SOURCE IN LISTS OPENSCP_DISCOVERED_TEST_SOURCES)
    list(FIND OPENSCP_REGISTERED_TEST_SOURCES "${TEST_SOURCE}"
        TEST_SOURCE_INDEX)
    if(TEST_SOURCE_INDEX EQUAL -1)
        message(FATAL_ERROR
            "Unregistered test source: ${TEST_SOURCE}. "
            "Add it with openscp_add_test(...).")
    endif()
endforeach()

# Unit-test sources use TestHarness and OPENSCP_TEST static registration. The
# CUSTOM_MAIN escape hatch is reserved for protocol scenarios whose exit code
# 77 preserves CTest's service/credential skip contract.
get_property(OPENSCP_HARNESS_TEST_SOURCES GLOBAL PROPERTY
    OPENSCP_HARNESS_TEST_SOURCES)
list(REMOVE_DUPLICATES OPENSCP_HARNESS_TEST_SOURCES)
foreach(TEST_SOURCE IN LISTS OPENSCP_HARNESS_TEST_SOURCES)
    file(READ "${TEST_SOURCE}" TEST_SOURCE_CONTENTS)
    if(NOT TEST_SOURCE_CONTENTS MATCHES "openscp::test::TestHarness")
        message(FATAL_ERROR
            "Test source bypasses TestHarness: ${TEST_SOURCE}. "
            "Use OPENSCP_TEST(...) auto-registration or mark a protocol "
            "integration scenario CUSTOM_MAIN.")
    endif()
endforeach()

get_property(OPENSCP_TEST_BINARY_TARGETS GLOBAL PROPERTY
    OPENSCP_TEST_BINARY_TARGETS)
add_custom_target(openscp_test_binaries
    DEPENDS ${OPENSCP_TEST_BINARY_TARGETS}
)
