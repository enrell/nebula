cmake_minimum_required(VERSION 3.21)
project(nebula VERSION 0.6.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# NEBULA_CORE_ONLY builds what needs only Qt Core, Network and Qml: nebula-fx (the forensic command line and MCP
# server, without the window) and the unit tests. For machines without Qt Quick and WebEngine, and for quick test loops.
option(NEBULA_CORE_ONLY "Build only nebula-fx and the unit tests (no window; needs no Qt Quick, WebEngine or libvterm)" OFF)

if(NEBULA_CORE_ONLY)
  find_package(Qt6 6.5 REQUIRED COMPONENTS Core Network Qml)
else()
  find_package(Qt6 6.5 REQUIRED COMPONENTS Quick Network Qml WebEngineQuick WebChannel)
endif()

# libvterm: the system one where there is one (Linux), the copy in third_party/ otherwise (Windows) or on request
option(NEBULA_BUNDLED_VTERM "Build the bundled libvterm instead of using the system one" ${WIN32})
if(NEBULA_CORE_ONLY)
  # the terminal is part of the window only
elseif(NEBULA_BUNDLED_VTERM)
  enable_language(C)
  file(GLOB NEBULA_VTERM_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/third_party/libvterm/src/*.c)
  add_library(vterm STATIC ${NEBULA_VTERM_SOURCES})
  target_include_directories(vterm PUBLIC third_party/libvterm/include PRIVATE third_party/libvterm/src)
  set_target_properties(vterm PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON)
  if(MSVC)
    target_compile_options(vterm PRIVATE /W0)
    target_compile_definitions(vterm PRIVATE _CRT_SECURE_NO_WARNINGS)
  else()
    target_compile_options(vterm PRIVATE -w)
  endif()
  set(NEBULA_VTERM_LIB vterm)
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(VTERM REQUIRED IMPORTED_TARGET vterm)
  set(NEBULA_VTERM_LIB PkgConfig::VTERM)
endif()

qt_standard_project_setup()
qt_policy(SET QTP0001 NEW)
qt_policy(SET QTP0004 NEW)

# Fast dev loop: the Debug build skips QML AOT compilation (qmlcachegen) and uses a cheap debug level.
# Use ccache and mold when present. UI-only changes need no rebuild: run with NEBULA_QML_DIR=qml (see `just dev`).
find_program(CCACHE_PROGRAM ccache)
if(CCACHE_PROGRAM)
  set(CMAKE_CXX_COMPILER_LAUNCHER ${CCACHE_PROGRAM})
endif()
if(NOT MSVC)
  find_program(MOLD_PROGRAM mold)
endif()
if(CMAKE_BUILD_TYPE STREQUAL "Debug" AND NOT MSVC)
  set(NEBULA_QML_FAST NO_CACHEGEN)
  set(CMAKE_CXX_FLAGS_DEBUG "-O0 -g1")
endif()

# The forensic layer (cases, evidence, custody, tool adapters) and what it shares with the rest: the MCP tool surface,
# the view checker (for view_show's description) and the platform helpers. Built into nebula and into nebula-fx.
set(NEBULA_FX_SOURCES
  src/forensics/fx.h src/forensics/fx.cpp
  src/forensics/case.h src/forensics/case.cpp
  src/forensics/runner.h src/forensics/runner.cpp
  src/forensics/patterns.h src/forensics/patterns.cpp
  src/forensics/dashboard.h src/forensics/dashboard.cpp
  src/forensics/casemodel.h src/forensics/casemodel.cpp
  src/forensics/web.h src/forensics/web.cpp
  src/forensics/apk.h src/forensics/apk.cpp
  src/forensics/android.h src/forensics/android.cpp
  src/forensics/instrument.h src/forensics/instrument.cpp
  src/forensics/native.h src/forensics/native.cpp
  src/forensics/report.h src/forensics/report.cpp
  src/forensics/team.h src/forensics/team.cpp
)
set(NEBULA_SHARED_CORE_SOURCES
  src/mcp.h src/mcp.cpp src/tools.h src/tools.cpp src/paths.h
  src/opencode.h src/opencode.cpp
  src/platform.h src/platform.cpp src/settings.h src/settings.cpp
  src/views/viewengine.h src/views/viewengine.cpp src/views/viewfiles.h src/views/viewfiles.cpp
)
# Compiled-in files. Each resource is built once, into an object library that the programs needing it link: added to
# each program instead, every one of them would regenerate the same .qt/rcc/qrc_<name>.cpp, and a parallel build could
# compile another program's half-written copy into an object without the files. Object files are linked whole, so the
# resource's static initializer stays (from a static library it would be dropped unless Q_INIT_RESOURCE named it).
# the case kit: role briefs, playbooks, methodology, Frida scripts and the mitmproxy addon (forensics/)
file(GLOB_RECURSE NEBULA_FX_KIT CONFIGURE_DEPENDS RELATIVE ${CMAKE_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/forensics/*)
add_library(nebula_fxkit OBJECT)
target_link_libraries(nebula_fxkit PRIVATE Qt6::Core)
qt_add_resources(nebula_fxkit fxkit PREFIX /nebula/forensics BASE forensics FILES ${NEBULA_FX_KIT})
# the view checker alone (nebula itself serves the whole renderer)
add_library(nebula_renderer_core OBJECT)
target_link_libraries(nebula_renderer_core PRIVATE Qt6::Core)
qt_add_resources(nebula_renderer_core renderer_core PREFIX /nebula/renderer BASE renderer/dist FILES renderer/dist/core.js)
set_target_properties(nebula_fxkit nebula_renderer_core PROPERTIES AUTOMOC OFF AUTOUIC OFF)   # generated code only

# The warnings our own code builds with (not libvterm's, not generated code): a change must not add any
function(nebula_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W3 /utf-8 /permissive-)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra)
  endif()
endfunction()

# Everything but the window, as one library for nebula-fx and the forensic tests
add_library(nebula_core STATIC ${NEBULA_FX_SOURCES} ${NEBULA_SHARED_CORE_SOURCES})
target_include_directories(nebula_core PUBLIC src)
target_link_libraries(nebula_core PUBLIC Qt6::Core Qt6::Network Qt6::Qml)
# NEBULA_BUILD names the exact source a binary came from (ISO/IEC 27041 asks a report to identify its tools): the
# commit as `git describe` gives it, "-dirty" when the tree had changes (untracked files included: they may be compiled
# in), or "unknown" outside a git checkout. -DNEBULA_BUILD_ID=... overrides it (a release, a package build).
# It is worked out at every build, not at configure time, so a tree edited since the last configure is never reported
# clean. The generated header nebula_build.h holds it; it is rewritten only when the id changes (a commit, a clean tree
# turning dirty), and every file that links nebula_core gets it as a forced include, so NEBULA_BUILD stays a string
# literal macro that any file can use, as NEBULA_VERSION is. A changed id recompiles those files.
set(NEBULA_GENERATED_DIR ${CMAKE_BINARY_DIR}/generated)
set(NEBULA_BUILD_SCRIPT ${CMAKE_BINARY_DIR}/nebula_build_id.cmake)
file(WRITE ${NEBULA_BUILD_SCRIPT} [=[
# generated by nebula's CMakeLists.txt: writes OUTPUT (nebula_build.h) when the build id changed
if(NOT OVERRIDE STREQUAL "")
  set(id "${OVERRIDE}")
else()
  # read-only git calls: --no-optional-locks keeps status from refreshing the index, so a build never holds the
  # repository's lock while someone commits
  execute_process(COMMAND git --no-optional-locks describe --always --abbrev=12 WORKING_DIRECTORY "${SOURCE_DIR}"
                  OUTPUT_VARIABLE id OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE rc)
  if(NOT rc EQUAL 0 OR id STREQUAL "")
    set(id "unknown")
  else()
    execute_process(COMMAND git --no-optional-locks status --porcelain WORKING_DIRECTORY "${SOURCE_DIR}"
                    OUTPUT_VARIABLE changes ERROR_QUIET RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0 OR NOT changes STREQUAL "")
      string(APPEND id "-dirty")
    endif()
  endif()
endif()
string(REPLACE "\\" "\\\\" literal "${id}")
string(REPLACE "\"" "\\\"" literal "${literal}")
set(content "// Generated at every build by CMakeLists.txt: the source this binary was built from.\n#ifndef NEBULA_BUILD\n#define NEBULA_BUILD \"${literal}\"\n#endif\n")
set(old "")
if(EXISTS "${OUTPUT}")
  file(READ "${OUTPUT}" old)
endif()
if(NOT old STREQUAL content)
  file(WRITE "${OUTPUT}" "${content}")
endif()
]=])
set(NEBULA_BUILD_ARGS -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT=${NEBULA_GENERATED_DIR}/nebula_build.h "-DOVERRIDE=${NEBULA_BUILD_ID}")
execute_process(COMMAND ${CMAKE_COMMAND} ${NEBULA_BUILD_ARGS} -P ${NEBULA_BUILD_SCRIPT})   # there from the first compile on
add_custom_target(nebula_build_id
  COMMAND ${CMAKE_COMMAND} ${NEBULA_BUILD_ARGS} -P ${NEBULA_BUILD_SCRIPT}
  BYPRODUCTS ${NEBULA_GENERATED_DIR}/nebula_build.h
  COMMENT "Checking the build id"
  VERBATIM)
add_dependencies(nebula_core nebula_build_id)
target_include_directories(nebula_core PUBLIC ${NEBULA_GENERATED_DIR})
if(MSVC)
  target_compile_options(nebula_core PUBLIC "/FI${NEBULA_GENERATED_DIR}/nebula_build.h")
else()
  target_compile_options(nebula_core PUBLIC "-include${NEBULA_GENERATED_DIR}/nebula_build.h")   # joined: a path with spaces stays one word
endif()
target_compile_definitions(nebula_core PUBLIC NEBULA_VERSION="${PROJECT_VERSION}")
if(MSVC)
  target_compile_definitions(nebula_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()
nebula_warnings(nebula_core)

add_executable(nebula-fx src/fxmain.cpp)
target_link_libraries(nebula-fx PRIVATE nebula_core nebula_fxkit nebula_renderer_core)
add_dependencies(nebula-fx nebula_build_id)
nebula_warnings(nebula-fx)

if(NOT NEBULA_CORE_ONLY)
qt_add_executable(nebula src/main.cpp)

# what differs between the systems: the pseudo terminal, and on Windows the process, console and credential helpers
if(WIN32)
  set(NEBULA_PLATFORM_SOURCES src/ptyprocess_win.cpp src/win/conpty.h src/win/conpty.cpp src/win/winproc.h src/win/winproc.cpp
                              src/win/winsecret.h src/win/winsecret.cpp)
  set_target_properties(nebula PROPERTIES WIN32_EXECUTABLE ON)   # a GUI program: no console window (see main.cpp for ctl/mcp)
else()
  set(NEBULA_PLATFORM_SOURCES src/ptyprocess_posix.cpp)
endif()

qt_add_qml_module(nebula
  URI Nebula
  VERSION 1.0
  ${NEBULA_QML_FAST}
  SOURCES
    src/theme.h src/theme.cpp
    src/terminalsession.h src/terminalsession.cpp
    src/terminalview.h src/terminalview.cpp
    src/workspace.h src/workspace.cpp
    src/agentdetect.h src/agentdetect.cpp
    src/restore.h src/restore.cpp
    src/filetree.h src/filetree.cpp
    src/editor/textbuffer.h src/editor/textbuffer.cpp src/editor/highlighter.h src/editor/highlighter.cpp
    src/editor/editorpane.h src/editor/editorpane.cpp src/editor/editorview.h src/editor/editorview.cpp
    src/apiserver.h src/apiserver.cpp
    src/cli.h src/cli.cpp
    src/secrets.h src/secrets.cpp src/profiles.h src/profiles.cpp src/llm.h src/llm.cpp
    src/integrations.h src/integrations.cpp src/launcher.h src/launcher.cpp
    src/ptyprocess.h ${NEBULA_PLATFORM_SOURCES}
    src/procinfo.h src/procinfo.cpp
    src/hostproto.h src/host.h src/host.cpp src/hostclient.h src/hostclient.cpp
    src/paneids.h
    src/views/viewpane.h src/views/viewpane.cpp src/views/viewweb.h src/views/viewweb.cpp
  QML_FILES
    qml/Main.qml
    qml/Icon.qml
    qml/IconButton.qml
    qml/Toggle.qml
    qml/Stepper.qml
    qml/Field.qml
    qml/SettingRow.qml
    qml/SettingsPage.qml
    qml/ContextMenu.qml
    qml/Button.qml
    qml/Choice.qml
    qml/Dialog.qml
    qml/LauncherDialog.qml
    qml/BroadcastDialog.qml
    qml/Sidebar.qml
    qml/TabBar.qml
    qml/PaneTree.qml
    qml/PaneFrame.qml
    qml/Badge.qml
    qml/Dropdown.qml
    qml/Kbd.qml
    qml/KeybindingsPage.qml
    qml/EditorContent.qml
    qml/QuickOpen.qml
    qml/Explorer.qml
    qml/CasePanel.qml
    qml/Card.qml
    qml/StatusBar.qml
    qml/StateMark.qml
    qml/OnboardingWizard.qml
    qml/ViewContent.qml
    qml/ViewModal.qml
  RESOURCES
    data/nebula-tray.png
    data/nebula-256.png
)

# Views: the document checker and the page renderer, built from renderer/ (see renderer/package.json).
# renderer/dist is committed, so building nebula needs no node.
# Chunk and asset names carry content hashes, so the list is globbed (CONFIGURE_DEPENDS re-globs on every build).
file(GLOB_RECURSE NEBULA_RENDERER_FILES CONFIGURE_DEPENDS RELATIVE ${CMAKE_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/renderer/dist/*)
list(FILTER NEBULA_RENDERER_FILES EXCLUDE REGEX "THIRD_PARTY_LICENSES\\.txt$")   # installed as a file, not served
qt_add_resources(nebula renderer
  PREFIX /nebula/renderer
  BASE renderer/dist
  FILES ${NEBULA_RENDERER_FILES}
)

target_link_libraries(nebula PRIVATE nebula_core nebula_fxkit Qt6::Quick Qt6::Network Qt6::Qml Qt6::WebEngineQuick Qt6::WebChannel ${NEBULA_VTERM_LIB})
add_dependencies(nebula nebula_build_id)
if(WIN32)
  target_link_libraries(nebula PRIVATE shell32 advapi32)
else()
  target_link_libraries(nebula PRIVATE util)
endif()
target_include_directories(nebula PRIVATE src src/editor)   # src/editor: the QML type registration includes editorview.h by name
nebula_warnings(nebula)
if(MOLD_PROGRAM)
  target_link_options(nebula PRIVATE -fuse-ld=mold)
endif()

endif() # NOT NEBULA_CORE_ONLY

enable_testing()
add_executable(test_agentdetect tests/test_agentdetect.cpp src/agentdetect.cpp)
target_include_directories(test_agentdetect PRIVATE src)
target_link_libraries(test_agentdetect PRIVATE Qt6::Core)
nebula_warnings(test_agentdetect)   # agentdetect.cpp is the window's: its warnings show in the core build too
add_test(NAME agentdetect COMMAND test_agentdetect)

# restore.cpp asks src/opencode.cpp (in nebula_core) how an opencode pane comes back
add_executable(test_restore tests/test_restore.cpp src/restore.cpp)
target_include_directories(test_restore PRIVATE src)
target_link_libraries(test_restore PRIVATE nebula_core nebula_fxkit nebula_renderer_core)
nebula_warnings(test_restore)
add_test(NAME restore COMMAND test_restore)

# opencode 2: session ids, the OSC 7501 state parser, model references, launch and restore command lines, the
# opencode-start helper (run through nebula-fx), the global integration and the MCP bridge's caller from params._meta
add_executable(test_opencode tests/test_opencode.cpp src/integrations.h src/integrations.cpp)
target_link_libraries(test_opencode PRIVATE nebula_core nebula_fxkit nebula_renderer_core)
add_dependencies(test_opencode nebula-fx)
nebula_warnings(test_opencode)
add_test(NAME opencode COMMAND test_opencode $<TARGET_FILE:nebula-fx>)

add_executable(test_editor tests/test_editor.cpp src/editor/textbuffer.cpp src/editor/highlighter.cpp)
target_include_directories(test_editor PRIVATE src)
target_link_libraries(test_editor PRIVATE Qt6::Core)
add_test(NAME editor COMMAND test_editor)

# the view checker inside V4 with the real file sandbox, over the same cases as `npm test` in renderer/
add_executable(test_views tests/test_views.cpp)
target_link_libraries(test_views PRIVATE nebula_core nebula_fxkit nebula_renderer_core)
nebula_warnings(test_views)
add_test(NAME views COMMAND test_views ${CMAKE_SOURCE_DIR}/renderer/test)

# the forensic layer: one test per module, all against throw-away cases in a temporary directory
foreach(fxtest case core dispatch web apk android instrument native report team)
  add_executable(test_fx_${fxtest} tests/test_fx_${fxtest}.cpp)
  target_link_libraries(test_fx_${fxtest} PRIVATE nebula_core nebula_fxkit nebula_renderer_core)
  nebula_warnings(test_fx_${fxtest})
  add_test(NAME fx_${fxtest} COMMAND test_fx_${fxtest} ${CMAKE_SOURCE_DIR}/tests/fx)
endforeach()

# the case plugin for opencode (forensics/opencode/nebula.js): `node --check`, then its tests against a fake nebula-fx
# with a mocked opencode. Skipped where node is not installed (the plugin runs inside opencode, which brings its own).
find_program(NODE_PROGRAM node)
if(NODE_PROGRAM)
  add_test(NAME opencode_plugin COMMAND ${NODE_PROGRAM} --test ${CMAKE_SOURCE_DIR}/tests/opencode/plugin.test.mjs)
else()
  message(STATUS "node not found: the opencode case plugin test (tests/opencode/plugin.test.mjs) is skipped")
endif()

if(WIN32)
  # the Win32 layer on its own, without Qt: a program on a pseudo console, process inspection, credentials
  add_executable(win_probe tests/win_probe.cpp src/win/conpty.cpp src/win/winproc.cpp src/win/winsecret.cpp)
  target_include_directories(win_probe PRIVATE src)
  target_link_libraries(win_probe PRIVATE shell32 advapi32)
  if(MSVC)
    target_compile_options(win_probe PRIVATE /W3 /utf-8)
  endif()
  add_test(NAME win_probe COMMAND win_probe)
endif()

if(NEBULA_CORE_ONLY)
  install(TARGETS nebula-fx RUNTIME DESTINATION bin)
elseif(WIN32)
  # a portable folder: nebula.exe, licenses next to it; the release workflow adds Qt with windeployqt
  install(TARGETS nebula nebula-fx RUNTIME DESTINATION .)
  install(FILES LICENSE renderer/dist/THIRD_PARTY_LICENSES.txt third_party/libvterm/LICENSE DESTINATION licenses)
else()
  install(TARGETS nebula nebula-fx RUNTIME DESTINATION bin)
  install(FILES data/nebula.desktop DESTINATION share/applications)
  install(FILES data/nebula-neb.xml DESTINATION share/mime/packages)
  install(FILES data/nebula.svg DESTINATION share/icons/hicolor/scalable/apps)
  install(FILES LICENSE renderer/dist/THIRD_PARTY_LICENSES.txt DESTINATION share/licenses/nebula)
endif()

if(NOT NEBULA_CORE_ONLY)
# Native .deb / .rpm packages (`cpack -G DEB` / `cpack -G RPM` in the build dir). Library dependencies are computed
# from the binary (dpkg-shlibdeps / rpm autoreq); QML and Wayland runtime modules are not linked, so list them here.
set(CPACK_PACKAGE_NAME nebula)
set(CPACK_PACKAGE_VENDOR enrell)
set(CPACK_PACKAGE_CONTACT "enrell <enrellsa10@proton.me>")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Native Qt Quick workspace manager for terminal AI agents")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/enrell/nebula")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_SOURCE_DIR}/LICENSE")
set(CPACK_PACKAGING_INSTALL_PREFIX /usr)
set(CPACK_STRIP_FILES ON)
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_SECTION devel)
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_DEPENDS "qml6-module-qtquick, qml6-module-qtquick-window, qml6-module-qtqml-workerscript, qml6-module-qtwebengine, qml6-module-qtwebchannel, qml6-module-qt-labs-platform, qt6-wayland")
set(CPACK_DEBIAN_PACKAGE_SUGGESTS "libsecret-tools")
set(CPACK_RPM_FILE_NAME RPM-DEFAULT)
set(CPACK_RPM_PACKAGE_LICENSE MIT)
set(CPACK_RPM_PACKAGE_GROUP "Development/Tools")
set(CPACK_RPM_PACKAGE_AUTOREQ ON)
set(CPACK_RPM_PACKAGE_REQUIRES "qt6-qtdeclarative, qt6-qtwayland, qt6-qtwebengine, qt6-qtwebchannel")
set(CPACK_RPM_PACKAGE_SUGGESTS "libsecret")
# do not claim ownership of standard system directories
set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION /usr/share/applications /usr/share/icons /usr/share/icons/hicolor
    /usr/share/icons/hicolor/scalable /usr/share/icons/hicolor/scalable/apps /usr/share/licenses)
include(CPack)
endif() # NOT NEBULA_CORE_ONLY (packaging)
