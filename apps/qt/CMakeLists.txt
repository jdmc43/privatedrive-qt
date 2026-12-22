# PrivateDrive's native desktop UI: Qt Widgets, talking to the same daemon
# as the Tauri app over its local socket.
cmake_minimum_required(VERSION 3.21)
project(PrivateDriveQt LANGUAGES C CXX)
if(APPLE)
	enable_language(OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 6.9 REQUIRED COMPONENTS Widgets Network Svg Pdf PdfWidgets Multimedia MultimediaWidgets)
qt_standard_project_setup()

# libvterm (MIT, third_party/libvterm): the private terminal's emulator.
file(GLOB VTERM_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libvterm/src/*.c")
add_library(vterm STATIC ${VTERM_SOURCES})
target_include_directories(vterm PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libvterm/include")
set_target_properties(vterm PROPERTIES C_STANDARD 99)

qt_add_executable(privatedrive-qt MACOSX_BUNDLE
	src/main.cpp
	src/Daemon.cpp src/Daemon.h
	src/Rpc.cpp src/Rpc.h
	src/FileModel.cpp src/FileModel.h
	src/MainWindow.cpp src/MainWindow.h
	src/Theme.cpp src/Theme.h
	src/Widgets.cpp src/Widgets.h
	src/Panels.cpp src/Panels.h
	src/Views.cpp src/Views.h
	src/Thumbnails.cpp src/Thumbnails.h
	src/Events.cpp src/Events.h
	src/Vault.cpp src/Vault.h
	src/Dialogs.cpp src/Dialogs.h
	src/Jobs.cpp src/Jobs.h
	src/Preview.cpp src/Preview.h
	src/DevScript.cpp
	src/Passphrase.cpp src/Passphrase.h
	src/Drives.cpp src/Drives.h
	src/Terminal.cpp src/Terminal.h
	src/Privacy.cpp src/Privacy.h
	src/Protection.cpp src/Protection.h
	src/Settings.cpp src/Settings.h
	src/Intake.cpp src/Intake.h
	src/Bundle.cpp src/Bundle.h
	src/Memory.cpp src/Memory.h src/MessageView.cpp src/MessageView.h src/OpeningSheet.cpp src/OpeningSheet.h
	src/Columns.cpp src/Columns.h
	src/Search.cpp src/Search.h
)
target_link_libraries(privatedrive-qt PRIVATE Qt6::Widgets Qt6::Network Qt6::Svg
	Qt6::Pdf Qt6::PdfWidgets Qt6::Multimedia Qt6::MultimediaWidgets vterm)
if(APPLE)
	target_sources(privatedrive-qt PRIVATE src/MacWindow.mm src/MacWindow.h src/IntakeMac.mm)
	target_link_libraries(privatedrive-qt PRIVATE "-framework AppKit")
endif()

# The icons: file kinds (Spacedrive's, Apache License 2.0, see NOTICE) and
# Phosphor glyphs (MIT, icons/phosphor/LICENSE).
set(ICONS "${CMAKE_CURRENT_SOURCE_DIR}/icons")
file(GLOB KIND_ICONS "${ICONS}/kinds/*.webp")
file(GLOB GLYPHS "${ICONS}/phosphor/*/*.svg")
qt_add_resources(privatedrive-qt "icons" PREFIX "/" BASE "${ICONS}" FILES ${KIND_ICONS} ${GLYPHS} "${ICONS}/PrivateDriveIcon.svg")
# The EFF large wordlist new passphrases are made from (CC BY 3.0 US).
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/data/effWordlist.ts" EFF_SOURCE)
string(REGEX MATCH "`([^`]*)`" EFF_MATCH "${EFF_SOURCE}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/eff_large_wordlist.txt" "${CMAKE_MATCH_1}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/data/effWordlist.ts")
qt_add_resources(privatedrive-qt "words" PREFIX "/" BASE "${CMAKE_CURRENT_BINARY_DIR}"
	FILES "${CMAKE_CURRENT_BINARY_DIR}/eff_large_wordlist.txt")
# The version, from VERSION at the top of the repository.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../../VERSION" PD_VERSION)
string(STRIP "${PD_VERSION}" PD_VERSION)
# Development builds run the daemon cargo built in this repository; a
# release finds everything in its bundle, and holds no path of this Mac.
get_filename_component(PD_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
# The service keeps nothing on any disk and makes no memory disk
# (sd-daemon --memory-session).
option(PRIVATEDRIVE_MEMORY_SESSION "Run the daemon with no data directory and no memory disk" ON)
if(PRIVATEDRIVE_MEMORY_SESSION)
	target_compile_definitions(privatedrive-qt PRIVATE PD_MEMORY_SESSION)
endif()
target_compile_definitions(privatedrive-qt PRIVATE
	$<$<CONFIG:Debug>:PD_REPO_ROOT="${PD_REPO}">
	PD_VERSION="${PD_VERSION}"
	# Debug builds only: the test script runner and test-only settings
	# (PRIVATEDRIVE_QT_SCRIPT, _START, _INSTANCE, _TRACE).
	$<$<CONFIG:Debug>:PD_DEV_HOOKS>
)
target_compile_options(privatedrive-qt PRIVATE $<$<NOT:$<CONFIG:Debug>>:-ffile-prefix-map=${PD_REPO}=.>)
# The app's icon: PrivateDrive's (an incognito hat and glasses).
set(PD_ICON "${CMAKE_CURRENT_SOURCE_DIR}/icons/icon.icns")
target_sources(privatedrive-qt PRIVATE "${PD_ICON}")
set_source_files_properties("${PD_ICON}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
set_target_properties(privatedrive-qt PROPERTIES
	MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in"
	MACOSX_BUNDLE_BUNDLE_NAME "PrivateDrive"
	MACOSX_BUNDLE_GUI_IDENTIFIER "com.privatedrive.qt"
	MACOSX_BUNDLE_ICON_FILE "icon.icns"
	MACOSX_BUNDLE_SHORT_VERSION_STRING "${PD_VERSION}"
	MACOSX_BUNDLE_BUNDLE_VERSION "${PD_VERSION}"
	MACOSX_BUNDLE_COPYRIGHT "Based on Spacedrive (Apache License 2.0)"
)
if(APPLE AND CMAKE_BUILD_TYPE STREQUAL "Debug")
	# Development builds only. A release is signed by build-qt-release.sh, and
	# never by this first: signed again, a file can keep bytes of the old
	# signature, and a development certificate holds its owner's name.
	# Signed after each build with the developer's stable identity (when one
	# is set up, see scripts/privatedrive/dev-sign.sh), as the release app
	# is: macOS then keeps the access granted to PrivateDrive (Desktop,
	# Documents...) across rebuilds. Without one it stays ad-hoc signed.
	add_custom_command(TARGET privatedrive-qt POST_BUILD
		COMMAND "${PD_REPO}/scripts/privatedrive/dev-sign.sh" "$<TARGET_BUNDLE_DIR:privatedrive-qt>"
		VERBATIM)
endif()
