cmake_minimum_required(VERSION 3.22)

# These values influence compiler and SDK selection, so establish them before
# project() enables CXX. CMake may create empty cache entries for both variables;
# testing only DEFINED would therefore leave an invalid empty deployment target
# in the generated Info.plist.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
        set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING
            "Minimum macOS version" FORCE)
    endif()
endif()

project(OpenSCP LANGUAGES CXX VERSION 1.3.0)

if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 20)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(OPENSCP_AUTHOR_NAME "luiscuellar31" CACHE STRING "Author display name")
set(OPENSCP_AUTHOR_URL "https://github.com/luiscuellar31" CACHE STRING
    "Author profile URL")
set(OPENSCP_REPOSITORY_URL "https://github.com/luiscuellar31/openscp" CACHE STRING
    "Project repository URL")
set(OPENSCP_ISSUES_URL "${OPENSCP_REPOSITORY_URL}/issues" CACHE STRING
    "Project issues URL")
set(OPENSCP_PACKAGE_KIND "manual" CACHE STRING "Installation kind: manual or appimage")
set(OPENSCP_UPDATE_PUBLIC_KEY "" CACHE STRING "Base64 raw Ed25519 AppImage update public key")
if(NOT OPENSCP_PACKAGE_KIND MATCHES "^(manual|appimage)$")
    message(FATAL_ERROR "Invalid OPENSCP_PACKAGE_KIND")
endif()
if(OPENSCP_UPDATE_PUBLIC_KEY)
    string(LENGTH "${OPENSCP_UPDATE_PUBLIC_KEY}" _update_key_length)
    if(NOT _update_key_length EQUAL 44 OR NOT OPENSCP_UPDATE_PUBLIC_KEY MATCHES "^[A-Za-z0-9+/]+=$")
        message(FATAL_ERROR "OPENSCP_UPDATE_PUBLIC_KEY must encode a raw 32-byte Ed25519 key")
    endif()
endif()
option(OPENSCP_ENABLE_SPARKLE "Enable signed native macOS updates" OFF)
set(OPENSCP_SPARKLE_FRAMEWORK "" CACHE PATH "Path to Sparkle.framework")
set(OPENSCP_SPARKLE_FEED_URL "" CACHE STRING "HTTPS Sparkle appcast URL")
set(OPENSCP_SPARKLE_PUBLIC_KEY "" CACHE STRING "Base64 Sparkle Ed25519 public key")
set(OPENSCP_SPARKLE_PLIST "")
if(OPENSCP_ENABLE_SPARKLE)
    string(LENGTH "${OPENSCP_SPARKLE_PUBLIC_KEY}" _sparkle_key_length)
    if(NOT APPLE OR NOT EXISTS "${OPENSCP_SPARKLE_FRAMEWORK}/Sparkle"
       OR NOT _sparkle_key_length EQUAL 44
       OR NOT OPENSCP_SPARKLE_PUBLIC_KEY MATCHES "^[A-Za-z0-9+/]+=$"
       OR NOT OPENSCP_SPARKLE_FEED_URL MATCHES "^https://[A-Za-z0-9./_-]+$")
        message(FATAL_ERROR "Sparkle requires macOS, its framework, an Ed25519 public key, and an HTTPS feed URL")
    endif()
    set(OPENSCP_SPARKLE_PLIST "
  <key>SUFeedURL</key><string>${OPENSCP_SPARKLE_FEED_URL}</string>
  <key>SUPublicEDKey</key><string>${OPENSCP_SPARKLE_PUBLIC_KEY}</string>
  <key>SUEnableAutomaticChecks</key><false/>
  <key>SUAutomaticallyUpdate</key><false/>
  <key>SUAllowsAutomaticUpdates</key><false/>
  <key>SUVerifyUpdateBeforeExtraction</key><true/>
  <key>SURequireSignedFeed</key><true/>")
endif()

if(CMAKE_BUILD_TYPE)
    set(OPENSCP_BUILD_TYPE_STR "${CMAKE_BUILD_TYPE}")
else()
    set(OPENSCP_BUILD_TYPE_STR "Multi-config")
endif()

set(OPENSCP_GIT_COMMIT "unknown")
find_package(Git QUIET)
if(GIT_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/.git")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${CMAKE_SOURCE_DIR}" rev-parse --short=12 HEAD
        OUTPUT_VARIABLE _git_commit
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(_git_commit)
        set(OPENSCP_GIT_COMMIT "${_git_commit}")
    endif()
endif()

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(OPENSCP_BUILD_TESTS "Build and run automated tests (CTest)" OFF)
option(OPENSCP_WERROR "Treat first-party compiler warnings as errors" OFF)
option(OPENSCP_BUILD_FUZZERS
       "Build Clang libFuzzer targets for untrusted protocol parsers" OFF)
option(OPENSCP_ENABLE_DEMO_MODE
       "Build a demo application: offline backend and seeded sample data" OFF)

if(OPENSCP_BUILD_FUZZERS AND
   NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR
        "OPENSCP_BUILD_FUZZERS requires Clang with libFuzzer support")
endif()
if(OPENSCP_BUILD_FUZZERS)
    include(CheckCXXSourceCompiles)
    set(_openscp_saved_required_flags "${CMAKE_REQUIRED_FLAGS}")
    set(_openscp_saved_required_link_options
        "${CMAKE_REQUIRED_LINK_OPTIONS}")
    set(CMAKE_REQUIRED_FLAGS
        "-fsanitize=fuzzer-no-link,address,undefined")
    set(CMAKE_REQUIRED_LINK_OPTIONS
        "-fsanitize=fuzzer,address,undefined")
    check_cxx_source_compiles([[
        #include <cstddef>
        #include <cstdint>
        extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t*,
                                               std::size_t) {
            return 0;
        }
    ]] OPENSCP_HAS_LIBFUZZER)
    set(CMAKE_REQUIRED_FLAGS "${_openscp_saved_required_flags}")
    set(CMAKE_REQUIRED_LINK_OPTIONS
        "${_openscp_saved_required_link_options}")
    if(NOT OPENSCP_HAS_LIBFUZZER)
        message(FATAL_ERROR
            "OPENSCP_BUILD_FUZZERS requires a usable Clang libFuzzer, "
            "AddressSanitizer, and UndefinedBehaviorSanitizer runtime. "
            "Apple Clang ships no libFuzzer; build the fuzzers on Linux, as "
            "CONTRIBUTING.md describes.")
    endif()
endif()

add_library(openscp_project_platform INTERFACE)
if(WIN32)
    # Windows 10 1809 is the oldest release Qt 6 and OpenSCP support. The
    # Unicode definitions select the UTF-16 Win32 API in every target, not
    # only in those that link Qt, which defines them too.
    target_compile_definitions(openscp_project_platform INTERFACE
        _WIN32_WINNT=0x0A00
        WINVER=0x0A00
        NTDDI_VERSION=0x0A000006
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        UNICODE
        _UNICODE
    )
endif()
if(MSVC)
    # Sources are UTF-8. Without /utf-8, MSVC reads them, and encodes narrow
    # string literals, in the system code page.
    target_compile_options(openscp_project_platform INTERFACE
        /utf-8
        /Zc:__cplusplus
    )
    # Qt defines it for its users too. The standard C functions it flags are
    # portable; the code avoids them where Windows needs another API, such as
    # fopen() for paths that are not ASCII.
    target_compile_definitions(openscp_project_platform INTERFACE
        _CRT_SECURE_NO_WARNINGS)
endif()

add_library(openscp_project_warnings INTERFACE)
if(MSVC)
    target_compile_options(openscp_project_warnings INTERFACE
        /W4
        /permissive-
    )
    if(OPENSCP_WERROR)
        target_compile_options(openscp_project_warnings INTERFACE /WX)
    endif()
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(openscp_project_warnings INTERFACE
        -Wall
        -Wextra
        -Wpedantic
        -Wshadow
        -Wformat=2
        -Wundef
        -Wconversion
        -Wsign-conversion
        -Wcast-qual
        -Wold-style-cast
        -Wnon-virtual-dtor
        -Woverloaded-virtual
    )
    if(OPENSCP_WERROR)
        target_compile_options(openscp_project_warnings INTERFACE -Werror)
    endif()
endif()

add_library(openscp_project_hardening INTERFACE)
if(MSVC)
    target_compile_options(openscp_project_hardening INTERFACE
        /GS
        /guard:cf
    )
    target_link_options(openscp_project_hardening INTERFACE
        /DYNAMICBASE
        /HIGHENTROPYVA
        /NXCOMPAT
        /GUARD:CF
    )
    # CET shadow stacks exist only on x64 processors.
    if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
        target_link_options(openscp_project_hardening INTERFACE /CETCOMPAT)
    endif()
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    set(OPENSCP_FORTIFY_SOURCE_LEVEL "AUTO" CACHE STRING
        "Linux _FORTIFY_SOURCE level (AUTO, 0, 1, 2, or 3)")
    set_property(CACHE OPENSCP_FORTIFY_SOURCE_LEVEL PROPERTY STRINGS
        AUTO 0 1 2 3)
    set(_openscp_fortify_source_level 0)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        if(OPENSCP_FORTIFY_SOURCE_LEVEL STREQUAL "AUTO")
            include(CheckCXXSourceCompiles)
            set(_openscp_saved_required_definitions
                "${CMAKE_REQUIRED_DEFINITIONS}")
            set(_openscp_saved_required_flags "${CMAKE_REQUIRED_FLAGS}")
            set(CMAKE_REQUIRED_DEFINITIONS "-D_FORTIFY_SOURCE=3")
            set(CMAKE_REQUIRED_FLAGS "-O2 -Werror")
            check_cxx_source_compiles([[
                #include <features.h>
                #if !defined(__USE_FORTIFY_LEVEL) || __USE_FORTIFY_LEVEL < 3
                #error _FORTIFY_SOURCE=3 is not fully supported
                #endif
                int main() { return 0; }
            ]] OPENSCP_HAS_FORTIFY_SOURCE_3)
            set(CMAKE_REQUIRED_DEFINITIONS
                "${_openscp_saved_required_definitions}")
            set(CMAKE_REQUIRED_FLAGS "${_openscp_saved_required_flags}")
            if(OPENSCP_HAS_FORTIFY_SOURCE_3)
                set(_openscp_fortify_source_level 3)
            else()
                set(_openscp_fortify_source_level 2)
            endif()
        elseif(OPENSCP_FORTIFY_SOURCE_LEVEL MATCHES "^[0-3]$")
            set(_openscp_fortify_source_level
                "${OPENSCP_FORTIFY_SOURCE_LEVEL}")
        else()
            message(FATAL_ERROR
                "OPENSCP_FORTIFY_SOURCE_LEVEL must be AUTO, 0, 1, 2, or 3")
        endif()
        message(STATUS
            "OpenSCP: _FORTIFY_SOURCE=${_openscp_fortify_source_level}")
    endif()
    target_compile_options(openscp_project_hardening INTERFACE
        -fstack-protector-strong
        $<$<PLATFORM_ID:Linux>:-fPIE>
    )
    if(_openscp_fortify_source_level GREATER 0)
        target_compile_definitions(openscp_project_hardening INTERFACE
            $<$<AND:$<PLATFORM_ID:Linux>,$<NOT:$<CONFIG:Debug>>>:_FORTIFY_SOURCE=${_openscp_fortify_source_level}>
        )
    endif()
    target_link_options(openscp_project_hardening INTERFACE
        $<$<PLATFORM_ID:Linux>:-pie>
        $<$<PLATFORM_ID:Linux>:-Wl,-z,relro,-z,now,-z,noexecstack>
    )
endif()

# Apply shared platform, quality and hardening policies to every first-party
# target declared below, including targets created by core and tests
# subdirectories.
link_libraries(openscp_project_platform openscp_project_warnings
               openscp_project_hardening)

set(OPENSCP_RECOMMENDED_QT_VERSION "6.11.2" CACHE STRING
    "Qt version used for official self-contained OpenSCP artifacts")
option(OPENSCP_ENFORCE_RECOMMENDED_QT_VERSION
       "Reject a Qt version other than OPENSCP_RECOMMENDED_QT_VERSION" OFF)

find_package(Qt6 REQUIRED COMPONENTS Widgets Network Svg LinguistTools)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
if(OPENSCP_ENFORCE_RECOMMENDED_QT_VERSION AND
   NOT Qt6_VERSION VERSION_EQUAL OPENSCP_RECOMMENDED_QT_VERSION)
    message(FATAL_ERROR
        "Official OpenSCP artifacts require Qt "
        "${OPENSCP_RECOMMENDED_QT_VERSION}, but CMake found Qt "
        "${Qt6_VERSION}. Community builds may use a compatible Qt 6 by "
        "leaving OPENSCP_ENFORCE_RECOMMENDED_QT_VERSION=OFF.")
endif()
message(STATUS
    "OpenSCP: Qt ${Qt6_VERSION} (official artifact baseline: "
    "${OPENSCP_RECOMMENDED_QT_VERSION})")
include(GNUInstallDirs)

# Some universal Qt SDKs cannot execute their arm64 host-tool slice on every
# supported development Mac even though the generated application is valid for
# arm64. The macOS helper scripts can provide Rosetta wrappers without changing
# the target architecture. Override Qt's imported tool targets so this also
# covers qt_add_translation() and qt_add_resources(), which do not consult the
# CMAKE_AUTO* executable variables.
set(OPENSCP_QT_HOST_TOOLS_DIR "" CACHE PATH
    "Optional directory containing runnable moc, uic, rcc, and lrelease wrappers")
if(OPENSCP_QT_HOST_TOOLS_DIR)
    foreach(_qt_host_tool IN ITEMS moc uic rcc lrelease)
        set(_qt_host_tool_path
            "${OPENSCP_QT_HOST_TOOLS_DIR}/${_qt_host_tool}")
        if(NOT EXISTS "${_qt_host_tool_path}")
            message(FATAL_ERROR
                "Missing Qt host-tool wrapper: ${_qt_host_tool_path}")
        endif()
        if(NOT TARGET "Qt6::${_qt_host_tool}")
            message(FATAL_ERROR
                "Qt host-tool target is unavailable: Qt6::${_qt_host_tool}")
        endif()
        foreach(_qt_imported_property IN ITEMS
                IMPORTED_LOCATION
                IMPORTED_LOCATION_DEBUG
                IMPORTED_LOCATION_RELEASE
                IMPORTED_LOCATION_RELWITHDEBINFO
                IMPORTED_LOCATION_MINSIZEREL)
            set_property(TARGET "Qt6::${_qt_host_tool}"
                PROPERTY "${_qt_imported_property}" "${_qt_host_tool_path}")
        endforeach()
    endforeach()
    message(STATUS
        "OpenSCP: using Qt host-tool wrappers from ${OPENSCP_QT_HOST_TOOLS_DIR}")
endif()

# Older Qt 6 SDKs on recent macOS versions may expose legacy AGL through
# WrapOpenGL.
# AGL no longer ships a linkable binary, so strip it to avoid link errors.
if (APPLE AND TARGET WrapOpenGL::WrapOpenGL)
    get_target_property(_wrapogl_libs WrapOpenGL::WrapOpenGL INTERFACE_LINK_LIBRARIES)
    if (_wrapogl_libs)
        set(_wrapogl_filtered "")
        foreach(_lib IN LISTS _wrapogl_libs)
            if (_lib STREQUAL "-framework AGL" OR _lib MATCHES "(^|/)AGL(\\.framework)?$")
                message(STATUS "OpenSCP: removing legacy OpenGL dependency '${_lib}'")
                continue()
            endif()
            list(APPEND _wrapogl_filtered "${_lib}")
        endforeach()
        set_target_properties(WrapOpenGL::WrapOpenGL PROPERTIES
            INTERFACE_LINK_LIBRARIES "${_wrapogl_filtered}")
    endif()
endif()

option(OPENSCP_BUILD_SECURE_ONLY "Disable insecure fallback for secrets storage" ON)

if (OPENSCP_BUILD_TESTS OR OPENSCP_ENABLE_DEMO_MODE)
    # Tests and demo builds answer from MockSftpClient, so openscp_core needs
    # the mock sources. A normal variable, unlike a forced cache entry, lets a
    # later configure without tests or demo leave the mock out again.
    set(OPENSCP_ENABLE_MOCK ON)
endif()

add_subdirectory(core)

if(OPENSCP_BUILD_FUZZERS)
    add_subdirectory(fuzz)
endif()

add_library(openscp_sync_logic STATIC
    ui/sync/SyncTypes.hpp
    ui/sync/SyncComparisonEngine.hpp
    ui/sync/SyncComparisonEngine.cpp
)

target_include_directories(openscp_sync_logic
    PUBLIC ${CMAKE_SOURCE_DIR}/ui
)

target_link_libraries(openscp_sync_logic PUBLIC Qt6::Core)

add_library(openscp_ui_logic STATIC
    ui/logic/updates/UpdateMetadata.hpp
    ui/logic/updates/UpdateMetadata.cpp
    ui/logic/updates/UpdateController.hpp
    ui/logic/updates/UpdateController.cpp
    ui/logic/updates/AppImageInstaller.hpp
    ui/logic/updates/AppImageInstaller.cpp
    ui/logic/updates/MacUpdater.hpp
    ui/logic/updates/WindowsSetupInstaller.hpp
    ui/logic/updates/WindowsSetupInstaller.cpp
    ui/logic/common/ActionReport.hpp
    ui/logic/common/ActionReport.cpp
    ui/logic/common/AppSettings.hpp
    ui/logic/common/AppSettings.cpp
    ui/logic/common/KeepAwake.hpp
    ui/logic/common/KeepAwake.cpp
    ui/logic/common/LocalLinks.hpp
    ui/logic/common/StagingStore.hpp
    ui/logic/common/StagingStore.cpp
    ui/logic/common/MainWindowSharedUtils.hpp
    ui/logic/common/MainWindowSharedUtils.cpp
    ui/logic/common/RowSelection.hpp
    ui/logic/common/RowSelection.cpp
    ui/logic/common/SingleInstance.hpp
    ui/logic/common/SingleInstance.cpp
    ui/logic/common/TimeUtils.hpp
    ui/logic/common/UiAlerts.hpp
    ui/logic/common/UiAlerts.cpp
    ui/logic/common/UiFormatters.hpp
    ui/logic/common/UiFormatters.cpp
    ui/logic/connections/ConnectionStatusCoordinator.hpp
    ui/logic/connections/ConnectionStatusCoordinator.cpp
    ui/logic/connections/HostKeyPromptCoordinator.hpp
    ui/logic/connections/HostKeyPromptCoordinator.cpp
    ui/logic/connections/SessionController.hpp
    ui/logic/connections/SessionController.cpp
    ui/logic/connections/SessionHealthMonitor.hpp
    ui/logic/connections/SessionHealthMonitor.cpp
    ui/logic/connections/TerminalCommandBuilder.hpp
    ui/logic/connections/TerminalCommandBuilder.cpp
    ui/logic/connections/TlsKeyTrust.hpp
    ui/logic/connections/TlsKeyTrust.cpp
    ui/logic/navigation/NavigationScope.hpp
    ui/logic/navigation/NavigationScope.cpp
    ui/logic/navigation/NavigationStore.hpp
    ui/logic/navigation/NavigationStore.cpp
    ui/logic/navigation/PaneController.hpp
    ui/logic/navigation/PaneController.cpp
    ui/logic/navigation/PathNavigationModel.hpp
    ui/logic/navigation/PathNavigationModel.cpp
    ui/logic/navigation/RemotePath.hpp
    ui/logic/navigation/RemotePath.cpp
    ui/logic/persistence/SavedSitesPersistence.hpp
    ui/logic/persistence/SavedSitesPersistence.cpp
    ui/logic/persistence/SecretStore.hpp
    ui/logic/persistence/SecretStore.cpp
    ui/logic/persistence/SiteCredentialRepository.hpp
    ui/logic/persistence/SiteCredentialRepository.cpp
    ui/logic/persistence/SiteEntry.hpp
    ui/logic/remote/LocalTreeDiscovery.hpp
    ui/logic/remote/LocalTreeDiscovery.cpp
    ui/logic/remote/RemoteActionController.hpp
    ui/logic/remote/RemoteActionController.cpp
    ui/logic/remote/RemoteModel.hpp
    ui/logic/remote/RemoteModel.cpp
    ui/logic/remote/RemoteOperationController.hpp
    ui/logic/remote/RemoteOperationController.cpp
    ui/logic/remote/RemoteOperationTypes.hpp
    ui/logic/remote/RemoteTreeWalker.hpp
    ui/logic/remote/RemoteTreeWalker.cpp
    ui/logic/sync/SyncCoordinator.hpp
    ui/logic/sync/SyncCoordinator.cpp
    ui/logic/transfers/BandwidthLimiter.hpp
    ui/logic/transfers/BandwidthLimiter.cpp
    ui/logic/transfers/ConflictCoordinator.hpp
    ui/logic/transfers/MarkOfTheWeb.hpp
    ui/logic/transfers/MarkOfTheWeb.cpp
    ui/logic/transfers/SpeedMeter.hpp
    ui/logic/transfers/TransferExecutor.hpp
    ui/logic/transfers/TransferExecutor.cpp
    ui/logic/transfers/TransferManager.hpp
    ui/logic/transfers/TransferManager.cpp
    ui/logic/transfers/TransferPresentation.hpp
    ui/logic/transfers/TransferPresentation.cpp
    ui/logic/transfers/TransferQueue.hpp
    ui/logic/transfers/TransferQueue.cpp
    ui/logic/transfers/TransferQueuePersistence.hpp
    ui/logic/transfers/TransferQueuePersistence.cpp
    ui/logic/transfers/TransferQueueWriter.hpp
    ui/logic/transfers/TransferQueueWriter.cpp
    ui/logic/transfers/TransferAutoClear.hpp
    ui/logic/transfers/TransferAutoClear.cpp
    ui/logic/transfers/TransferTaskControls.hpp
    ui/logic/transfers/TransferTaskControls.cpp
    ui/logic/transfers/TransferTypes.hpp
    ui/logic/transfers/TransferUiController.hpp
    ui/logic/transfers/TransferUiController.cpp
)

target_include_directories(openscp_ui_logic
    PRIVATE ${CMAKE_CURRENT_BINARY_DIR}
    PUBLIC
        ${CMAKE_SOURCE_DIR}/core/include
        ${CMAKE_SOURCE_DIR}/ui
)

target_link_libraries(openscp_ui_logic
    PRIVATE OpenSSL::Crypto
    PUBLIC
        Qt6::Widgets
        Qt6::Network
        openscp_core
        openscp_sync_logic
)

if(WIN32)
    # ShellExecuteExW starts the update setup elevated for all-users
    # installations; Urlmon maps a download's source to its security zone.
    target_link_libraries(openscp_ui_logic PRIVATE Shell32 Ole32 Urlmon)
elseif(NOT APPLE)
    # The desktop portal; Qt's own GUI library uses Qt D-Bus too.
    find_package(Qt6 REQUIRED COMPONENTS DBus)
    target_link_libraries(openscp_ui_logic PRIVATE Qt6::DBus)
endif()

if(OPENSCP_ENABLE_SPARKLE)
    target_sources(openscp_ui_logic PRIVATE ui/logic/updates/MacUpdater.mm)
    set_source_files_properties(ui/logic/updates/MacUpdater.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_compile_options(openscp_ui_logic PRIVATE "$<$<COMPILE_LANGUAGE:OBJCXX>:-F${OPENSCP_SPARKLE_FRAMEWORK}/..>")
    target_link_libraries(openscp_ui_logic PRIVATE "${OPENSCP_SPARKLE_FRAMEWORK}")
else()
    target_sources(openscp_ui_logic PRIVATE ui/logic/updates/MacUpdater.cpp)
endif()

add_library(openscp_ui_widgets STATIC
    ui/widgets/common/AppIcon.hpp
    ui/widgets/common/AppIcon.cpp
    ui/widgets/common/AppStyle.hpp
    ui/widgets/common/AppStyle.cpp
    ui/widgets/common/FusionAppStyle.hpp
    ui/widgets/common/FusionAppStyle.cpp
    ui/widgets/common/Appearance.hpp
    ui/widgets/common/Appearance.cpp
    ui/widgets/common/ElidedLabel.hpp
    ui/widgets/common/ElidedLabel.cpp
    ui/widgets/common/PaletteIcon.hpp
    ui/widgets/common/PaletteIcon.cpp
    ui/widgets/common/StatusCell.hpp
    ui/widgets/common/StatusCell.cpp
    ui/widgets/common/StretchedColumns.hpp
    ui/widgets/common/StretchedColumns.cpp
    ui/widgets/common/TwoLineItemDelegate.hpp
    ui/widgets/common/TwoLineItemDelegate.cpp
    ui/widgets/common/FocusTraversalController.hpp
    ui/widgets/common/FocusTraversalController.cpp
    ui/widgets/common/HeaderColumnMenu.hpp
    ui/widgets/common/HeaderColumnMenu.cpp
    ui/widgets/common/InputModalityTracker.hpp
    ui/widgets/common/InputModalityTracker.cpp
    ui/widgets/common/KeyboardFocusIndicator.hpp
    ui/widgets/common/KeyboardFocusIndicator.cpp
    ui/widgets/common/ToolbarKeyboardNavigation.hpp
    ui/widgets/common/ToolbarKeyboardNavigation.cpp
    ui/widgets/dialogs/AboutDialog.hpp
    ui/widgets/dialogs/AboutDialog.cpp
    ui/widgets/dialogs/AuthenticationInput.hpp
    ui/widgets/dialogs/AuthenticationInput.cpp
    ui/widgets/dialogs/ConnectionChoices.hpp
    ui/widgets/dialogs/ConnectionChoices.cpp
    ui/widgets/dialogs/ConnectionDialog.hpp
    ui/widgets/dialogs/ConnectionDialog.cpp
    ui/widgets/dialogs/PermissionsDialog.hpp
    ui/widgets/dialogs/PermissionsDialog.cpp
    ui/widgets/dialogs/SettingsDialog.hpp
    ui/widgets/dialogs/SettingsDialog.cpp
    ui/widgets/dialogs/SiteManagerDialog.hpp
    ui/widgets/dialogs/SiteManagerDialog.cpp
    ui/widgets/dialogs/SyncDialog.hpp
    ui/widgets/dialogs/SyncDialog.cpp
    ui/widgets/dialogs/TransferQueueDialog.hpp
    ui/widgets/dialogs/TransferQueueDialog.cpp
    ui/widgets/files/DragAwareTreeView.hpp
    ui/widgets/files/DragAwareTreeView.cpp
    ui/widgets/files/FileIcons.hpp
    ui/widgets/files/FileIcons.cpp
    ui/widgets/files/PanelHeader.hpp
    ui/widgets/files/PanelHeader.cpp
    ui/widgets/navigation/OpenPathDialog.hpp
    ui/widgets/navigation/OpenPathDialog.cpp
    ui/widgets/navigation/PathNavigationBar.hpp
    ui/widgets/navigation/PathNavigationBar.cpp
    ui/widgets/navigation/PlacesDialogs.hpp
    ui/widgets/navigation/PlacesDialogs.cpp
    ui/widgets/navigation/SavedSiteList.hpp
    ui/widgets/navigation/SavedSiteList.cpp
    ui/widgets/platform/PlatformFilePicker.hpp
    ui/widgets/platform/PlatformFilePicker_p.hpp
    ui/widgets/platform/PlatformFilePicker.cpp
    ui/widgets/platform/PlatformPathActions.hpp
    ui/widgets/platform/PlatformPathActions_p.hpp
    ui/widgets/platform/PlatformPathActions.cpp
    ui/widgets/transfers/TransferStrip.hpp
    ui/widgets/transfers/TransferStrip.cpp
)

if(APPLE)
    target_sources(openscp_ui_widgets PRIVATE
        ui/widgets/common/MacAppStyle.hpp
        ui/widgets/common/MacAppStyle.cpp
        ui/widgets/platform/PlatformFilePicker_mac.mm)
    target_link_libraries(openscp_ui_widgets PRIVATE "-framework AppKit")
elseif(WIN32)
    target_sources(openscp_ui_widgets PRIVATE
        ui/widgets/platform/PlatformFilePicker_win.cpp)
    target_link_libraries(openscp_ui_widgets PRIVATE Ole32 Shell32)
else()
    target_sources(openscp_ui_widgets PRIVATE
        ui/widgets/platform/PlatformFilePicker_qt.cpp)
endif()

target_include_directories(openscp_ui_widgets
    PUBLIC ${CMAKE_SOURCE_DIR}/ui
    PRIVATE ${CMAKE_CURRENT_BINARY_DIR}
)

target_link_libraries(openscp_ui_widgets
    PUBLIC
        openscp_ui_logic
        Qt6::Widgets
        Qt6::Svg
)

add_library(openscp_main_window STATIC
    ui/app/MainWindow.hpp
    ui/app/MainWindow.cpp
    ui/app/MainWindowConnection.cpp
    ui/app/MainWindowLayout.cpp
    ui/app/MainWindowLocalOps.cpp
    ui/app/MainWindowRemoteOps.cpp
    ui/app/MainWindowSync.cpp
    ui/app/MainWindowTransfers.cpp
    ui/app/MainWindowUpdates.cpp
)

target_include_directories(openscp_main_window
    PUBLIC ${CMAKE_SOURCE_DIR}/ui
)

target_link_libraries(openscp_main_window
    PUBLIC openscp_ui_widgets
)

add_executable(openscp
    ui/app/main.cpp
)

# Libsecret (Linux): link if available to store secrets securely
find_package(PkgConfig QUIET)
if (PkgConfig_FOUND)
    pkg_check_modules(LIBSECRET QUIET IMPORTED_TARGET libsecret-1)
    if (TARGET PkgConfig::LIBSECRET)
        # libsecret pulls in GLib C headers that legitimately use C-style casts.
        # Keep third-party diagnostics out of the first-party -Werror policy.
        target_include_directories(openscp_ui_logic SYSTEM PRIVATE
            ${LIBSECRET_INCLUDE_DIRS})
        target_link_libraries(openscp_ui_logic PRIVATE
            PkgConfig::LIBSECRET)
        target_compile_definitions(openscp_ui_logic PUBLIC HAVE_LIBSECRET=1)
    endif()
endif()

if (OPENSCP_BUILD_TESTS)
    include(CTest)
    enable_testing()
    add_subdirectory(tests)
endif()

# Generate a header with the application version from CMake project version
configure_file(ui/app/AppVersion.hpp.in
               ${CMAKE_CURRENT_BINARY_DIR}/AppVersion.hpp @ONLY)

target_include_directories(openscp PRIVATE
    ${CMAKE_SOURCE_DIR}/core/include
    ${CMAKE_CURRENT_BINARY_DIR}
)

target_link_libraries(openscp PRIVATE
    openscp_main_window
)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_custom_target(openscp_hardening_check
        COMMAND "${CMAKE_SOURCE_DIR}/scripts/verify/linux-hardening.sh"
                "$<TARGET_FILE:openscp>"
        DEPENDS openscp
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        COMMENT "Verifying ELF hardening for OpenSCP"
        VERBATIM
    )
endif()

if (APPLE)
    target_link_libraries(openscp_ui_logic PRIVATE
        "-framework CoreFoundation"
        "-framework IOKit"
        "-framework Security"
    )
elseif(WIN32)
    # CryptProtectData/CryptUnprotectData provide per-user encrypted secret
    # storage without placing plaintext credentials in application settings.
    target_link_libraries(openscp_ui_logic PRIVATE Crypt32)
endif()

###############################################################################
# macOS bundle (OpenSCP.app)
# - Produce a proper .app bundle directly from CMake
# - Inject Info.plist from assets/macos/Info.plist.in
# - Set RPATH so dylibs are resolved from @executable_path/../Frameworks
###############################################################################
if(APPLE)
    # Bundle identifier propagated into Info.plist
    if(OPENSCP_ENABLE_SPARKLE)
        add_custom_command(TARGET openscp POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E rm -rf
                "$<TARGET_BUNDLE_DIR:openscp>/Contents/Frameworks/Sparkle.framework"
            COMMAND /usr/bin/ditto
                "${OPENSCP_SPARKLE_FRAMEWORK}"
                "$<TARGET_BUNDLE_DIR:openscp>/Contents/Frameworks/Sparkle.framework"
            VERBATIM)
    endif()
    set(BUNDLE_ID "io.github.luiscuellar31.openscp" CACHE STRING "macOS bundle identifier")

    # Configure Info.plist from template
    set(_INFO_PLIST_IN  "${CMAKE_SOURCE_DIR}/assets/macos/Info.plist.in")
    set(_INFO_PLIST_OUT "${CMAKE_CURRENT_BINARY_DIR}/OpenSCP-Info.plist")

    # Variables used by Info.plist.in (@VAR@)
    set(BUNDLE_IDENTIFIER       "${BUNDLE_ID}")
    set(PRODUCT_NAME            "OpenSCP")
    set(EXECUTABLE_NAME         "OpenSCP")
    set(ICON_FILE               "OpenSCP")                    # without .icns extension
    set(MINIMUM_SYSTEM_VERSION  "${CMAKE_OSX_DEPLOYMENT_TARGET}")
    set(VERSION_SHORT           "${PROJECT_VERSION}")
    set(VERSION                 "${PROJECT_VERSION}")
    string(TIMESTAMP CURRENT_YEAR "%Y")

    configure_file("${_INFO_PLIST_IN}" "${_INFO_PLIST_OUT}" @ONLY)

    # Convert target into a macOS bundle and set output name to OpenSCP
    set_target_properties(openscp PROPERTIES
        MACOSX_BUNDLE TRUE
        OUTPUT_NAME "OpenSCP"                                 # OpenSCP.app and inner binary 'OpenSCP'
        MACOSX_BUNDLE_INFO_PLIST "${_INFO_PLIST_OUT}"

        # Ensure runtime search path resolves to bundled Frameworks directory
        INSTALL_RPATH "@executable_path/../Frameworks"
        BUILD_WITH_INSTALL_RPATH TRUE
    )

    # Bundle icon (.icns) for Finder/Dock.
    set(_APP_ICON_FILE "${CMAKE_SOURCE_DIR}/assets/macos/${ICON_FILE}.icns")
    if (EXISTS "${_APP_ICON_FILE}")
        set_source_files_properties("${_APP_ICON_FILE}" PROPERTIES
            MACOSX_PACKAGE_LOCATION "Resources")
        target_sources(openscp PRIVATE "${_APP_ICON_FILE}")
        set_target_properties(openscp PROPERTIES MACOSX_BUNDLE_ICON_FILE "${ICON_FILE}.icns")
    else()
        message(WARNING "Bundle icon missing: expected ${_APP_ICON_FILE}")
    endif()

    # Keep regular build fast/simple. Packaging/deployment is handled by:
    #   ./scripts/macos.sh app|pkg|dmg|dist
    # which runs scripts/package/macos.sh (macdeployqt + signing/notarization flow).
endif()

###############################################################################
# Windows executable (OpenSCP.exe)
# - GUI subsystem, so starting the application opens no console window
# - Icon, version information and application manifest
###############################################################################
if(WIN32)
    set(OPENSCP_WINDOWS_ICON_FILE
        "${CMAKE_SOURCE_DIR}/assets/windows/OpenSCP.ico")
    string(TIMESTAMP CURRENT_YEAR "%Y")
    configure_file(assets/windows/OpenSCP.rc.in
                   "${CMAKE_CURRENT_BINARY_DIR}/OpenSCP.rc" @ONLY)
    target_sources(openscp PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}/OpenSCP.rc"
        assets/windows/OpenSCP.manifest
    )
    set_target_properties(openscp PROPERTIES
        WIN32_EXECUTABLE TRUE
        OUTPUT_NAME "OpenSCP"
    )
endif()

if (OPENSCP_BUILD_SECURE_ONLY)
    target_compile_definitions(openscp_ui_logic
        PUBLIC OPENSCP_BUILD_SECURE_ONLY=1)
endif()

if (OPENSCP_ENABLE_DEMO_MODE)
    # PUBLIC so the application target sees it too: main() renames the app and
    # seeds the sample data. Never set in a release build, which is why the
    # demo backend cannot be reached from one.
    target_compile_definitions(openscp_core PUBLIC OPENSCP_DEMO_MODE=1)
    target_compile_definitions(openscp_ui_logic PUBLIC OPENSCP_DEMO_MODE=1)
    target_sources(openscp_ui_logic PRIVATE ui/logic/demo/DemoData.cpp)
    message(STATUS
        "OpenSCP: demo mode ON. This build has no network backend.")
endif()

# Translations: compile TS catalogs to QM and embed as resources.
# .ts files live in the top-level 'translations/' folder.
qt_add_translation(QM_FILES
    translations/openscp_de.ts
    translations/openscp_en.ts
    translations/openscp_es.ts
    translations/openscp_fr.ts
    translations/openscp_pt.ts
)
# Set relative aliases for resources to avoid absolute paths in the qrc.
foreach(qm ${QM_FILES})
    get_filename_component(_qm_name "${qm}" NAME)
    set_source_files_properties(${qm} PROPERTIES QT_RESOURCE_ALIAS "${_qm_name}")
endforeach()
qt_add_resources(openscp i18n
    PREFIX "/i18n"
    FILES ${QM_FILES}
)

# Application icons. Packaged as Qt resources.
set(ICON_FILES
    assets/icons/action-close.svg
    assets/icons/action-connect.svg
    assets/icons/action-connect-32.svg
    assets/icons/action-copy.svg
    assets/icons/action-delete.svg
    assets/icons/action-disconnect.svg
    assets/icons/action-disconnect-32.svg
    assets/icons/action-download.svg
    assets/icons/action-download-32.svg
    assets/icons/action-favorite-active.svg
    assets/icons/action-favorite-inactive.svg
    assets/icons/action-go-home.svg
    assets/icons/action-go-up.svg
    assets/icons/action-hide-password.svg
    assets/icons/action-open-favorites.svg
    assets/icons/action-open-favorites-32.svg
    assets/icons/action-move-to-left.svg
    assets/icons/action-move-to-right.svg
    assets/icons/action-more.svg
    assets/icons/action-new-file.svg
    assets/icons/action-new-folder.svg
    assets/icons/action-open-folder.svg
    assets/icons/action-open-folder-32.svg
    assets/icons/action-open-folder-remote.svg
    assets/icons/action-open-folder-remote-32.svg
    assets/icons/action-open-history.svg
    assets/icons/action-open-history-32.svg
    assets/icons/action-open-saved-sites.svg
    assets/icons/action-open-saved-sites-32.svg
    assets/icons/action-open-terminal.svg
    assets/icons/action-open-transfer-queue.svg
    assets/icons/action-open-transfer-queue-32.svg
    assets/icons/action-open-settings.svg
    assets/icons/action-open-settings-32.svg
    assets/icons/action-overflow.svg
    assets/icons/action-pause.svg
    assets/icons/action-permissions.svg
    assets/icons/action-refresh.svg
    assets/icons/action-resume.svg
    assets/icons/action-search-item.svg
    assets/icons/action-show-password.svg
    assets/icons/action-sync.svg
    assets/icons/action-sync-32.svg
    assets/icons/action-rename.svg
    assets/icons/action-upload.svg
    assets/icons/action-upload-32.svg
    assets/icons/file.svg
    assets/icons/file-archive.svg
    assets/icons/file-audio.svg
    assets/icons/file-code.svg
    assets/icons/file-config.svg
    assets/icons/file-image.svg
    assets/icons/file-key.svg
    assets/icons/file-link.svg
    assets/icons/file-pdf.svg
    assets/icons/file-script.svg
    assets/icons/file-sheet.svg
    assets/icons/file-text.svg
    assets/icons/file-video.svg
    assets/icons/folder.svg
    assets/icons/folder-32.svg
    assets/icons/folder-link.svg
    assets/icons/place-computer.svg
    assets/icons/place-server.svg
    assets/icons/place-server-light.svg
    assets/icons/settings-keyboard.svg
    assets/icons/settings-network.svg
    assets/icons/settings-security.svg
    assets/icons/settings-staging.svg
    assets/icons/status-canceled.svg
    assets/icons/status-completed.svg
    assets/icons/status-error.svg
    assets/icons/status-paused.svg
    assets/icons/status-running.svg
    assets/icons/status-secure.svg
    assets/icons/status-skipped.svg
    assets/icons/status-waiting.svg
    assets/icons/status-warning.svg
)

# Aliases for stable paths: /assets/icons/<name>
foreach(icon ${ICON_FILES})
    get_filename_component(_name ${icon} NAME)
    set_source_files_properties(${icon} PROPERTIES QT_RESOURCE_ALIAS icons/${_name})
endforeach()

qt_add_resources(openscp_ui_widgets app_icons
    PREFIX "/assets"
    FILES ${ICON_FILES}
)

# The application icon in each style, at the sizes scripts/icons generates,
# under its repository path: /assets/icons/app/<style>/openscp-<size>.png
set(OPENSCP_APP_ICON_SIZES 16 24 32 48 64 128 256 512)
set(APP_ICON_STYLE_FILES)
foreach(_style IN ITEMS standard macos-light macos-dark)
    foreach(_size IN LISTS OPENSCP_APP_ICON_SIZES)
        list(APPEND APP_ICON_STYLE_FILES
            assets/icons/app/${_style}/openscp-${_size}.png)
    endforeach()
endforeach()

qt_add_resources(openscp_ui_widgets app_icon_styles
    PREFIX "/"
    FILES ${APP_ICON_STYLE_FILES}
)

qt_add_resources(openscp_ui_widgets credits
    PREFIX "/credits"
    BASE docs/credits
    FILES
        docs/credits/CREDITS.md
        docs/credits/LGPL_COMPLIANCE.md
        docs/credits/LICENSES/OpenSSL-Apache-2.0.txt
        docs/credits/LICENSES/Sparkle-license.txt
        docs/credits/LICENSES/Qt-LGPL-3.0.txt
        docs/credits/LICENSES/libcurl-curl-license.txt
        docs/credits/LICENSES/libssh2-BSD-3-Clause.txt
        docs/credits/LICENSES/tinyxml2-zlib-license.txt
        docs/credits/LICENSES/zlib-license.txt
)

if(UNIX AND NOT APPLE)
    # Desktop entry and app icon installation for Linux (XDG paths)
    set(APP_DESKTOP_FILE assets/linux/openscp.desktop)
    set(APP_ICON_NAME    openscp) # must match Icon= in the .desktop

    # Install binary
    install(TARGETS openscp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

    # Install .desktop file
    install(FILES ${APP_DESKTOP_FILE}
                    DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/applications)

    # Install the standard app icon where desktops expect it: the hicolor
    # theme at every size, and pixmaps at 256 for broad compatibility
    foreach(_size IN LISTS OPENSCP_APP_ICON_SIZES)
        install(FILES assets/icons/app/standard/openscp-${_size}.png
                        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/${_size}x${_size}/apps
                        RENAME ${APP_ICON_NAME}.png)
    endforeach()

    install(FILES assets/icons/app/standard/openscp-256.png
                    DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/pixmaps
                    RENAME ${APP_ICON_NAME}.png)
endif()
