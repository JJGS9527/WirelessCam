# Wireless camera PC app: self-built C++ UI (Win32 + Direct3D 11 + Direct2D + DirectWrite) and a
# Rust core library. Build with tools\build-pc.cmd (Visual Studio C++ tools, CMake, Ninja, cargo).
cmake_minimum_required(VERSION 3.28)
project(WirelessCam VERSION 0.7.1 LANGUAGES CXX)

if(NOT MSVC)
  message(FATAL_ERROR "Build with Visual Studio's C++ compiler (tools\\build-pc.cmd).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Distributable builds use the static MSVC runtime on both sides of the FFI.
# Keep the developer configurations (including RelWithDebInfo) unchanged.
set(CORE_ENV)
if(CMAKE_BUILD_TYPE STREQUAL "Release")
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
  # C++/WinRT stores __builtin_FILE() in HRESULT diagnostics. Keep absolute
  # checkout paths out of distributed executables, across all WinRT callers.
  add_compile_definitions(WINRT_NO_SOURCE_LOCATION)
  string(ASCII 31 FLAG_SEP)
  set(FLAGS "$ENV{CARGO_ENCODED_RUSTFLAGS}")
  if(FLAGS STREQUAL "" AND NOT "$ENV{RUSTFLAGS}" STREQUAL "")
    string(REGEX REPLACE "[ \t]+" "${FLAG_SEP}" FLAGS "$ENV{RUSTFLAGS}")
  endif()
  if(NOT FLAGS STREQUAL "")
    string(APPEND FLAGS "${FLAG_SEP}")
  endif()
  string(APPEND FLAGS "-Ctarget-feature=+crt-static")
  # Cargo retains source locations for panic messages, even without debug symbols.
  get_filename_component(REPOSITORY_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
  foreach(ROOT IN ITEMS "$ENV{USERPROFILE}" "$ENV{CARGO_HOME}" "$ENV{RUSTUP_HOME}"
                        "${REPOSITORY_ROOT}" "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}"
                        "$ENV{WCAM_RUST_VENDOR}")
    if(NOT ROOT STREQUAL "")
      file(TO_CMAKE_PATH "${ROOT}" PORTABLE_ROOT)
      file(TO_NATIVE_PATH "${ROOT}" NATIVE_ROOT)
      foreach(PREFIX IN ITEMS "${PORTABLE_ROOT}" "${NATIVE_ROOT}")
        string(APPEND FLAGS "${FLAG_SEP}--remap-path-prefix=${PREFIX}=/build")
      endforeach()
    endif()
  endforeach()
  set(CORE_ENV ${CMAKE_COMMAND} -E env "CARGO_ENCODED_RUSTFLAGS=${FLAGS}" "CARGO_PROFILE_RELEASE_DEBUG=0")
else()
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
endif()
file(WRITE "${CMAKE_BINARY_DIR}/msvc-runtime.txt" "${CMAKE_MSVC_RUNTIME_LIBRARY}\n")

# ---------------------------------------------------------------------------------------------
# Rust core (pc/core), built by cargo as a static library.
find_program(CARGO cargo REQUIRED)
set(CORE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/core)
set(CORE_TARGET_DIR ${CMAKE_BINARY_DIR}/cargo)
set(CORE_LIB ${CORE_TARGET_DIR}/release/wcam_core.lib)
add_custom_target(wcam_core_build
  COMMAND ${CORE_ENV} ${CARGO} build --locked --release --lib --manifest-path ${CORE_DIR}/Cargo.toml --target-dir ${CORE_TARGET_DIR}
  BYPRODUCTS ${CORE_LIB}
  WORKING_DIRECTORY ${CORE_DIR}
  COMMENT "Building the Rust core with cargo"
  USES_TERMINAL VERBATIM)
add_library(wcam_core STATIC IMPORTED)
set_target_properties(wcam_core PROPERTIES
  IMPORTED_LOCATION ${CORE_LIB}
  INTERFACE_INCLUDE_DIRECTORIES ${CORE_DIR}/include)
# From `rustc --print native-static-libs`.
target_link_libraries(wcam_core INTERFACE kernel32 ntdll userenv ws2_32 dbghelp)
add_dependencies(wcam_core wcam_core_build)

# ---------------------------------------------------------------------------------------------
# UI library (pc/ui): windows, drawing, widgets. Windows only.
add_library(wcam_ui STATIC
  ui/Base.h ui/Base.cpp
  ui/Theme.h
  ui/Gfx.h ui/Gfx.cpp
  ui/Widget.h ui/Widget.cpp
  ui/Window.h ui/Window.cpp
  ui/Controls.h ui/Controls.cpp
  ui/TextEdit.h ui/TextEdit.cpp)
target_include_directories(wcam_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(wcam_ui PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_compile_options(wcam_ui PUBLIC /utf-8 /W4 /permissive- /Zc:__cplusplus /EHsc /MP)
target_link_libraries(wcam_ui PUBLIC d3d11 dxgi d2d1 dwrite windowscodecs imm32 dwmapi ole32 shell32 uuid user32 gdi32)

# ---------------------------------------------------------------------------------------------
# Prefer an explicit CMake path, then FFMPEG_DIR from the environment, then a local SDK.
# Only tools/build-pc.cmd opts in to downloading a missing dependency.
option(WCAM_DOWNLOAD_FFMPEG "Fetch a shared FFmpeg SDK when missing" OFF)
if(NOT FFMPEG_DIR)
  set(FFMPEG_ARGS -ForCMake)
  if(NOT WCAM_DOWNLOAD_FFMPEG)
    list(APPEND FFMPEG_ARGS -NoDownload)
  endif()
  execute_process(
    COMMAND powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass
            -File "${CMAKE_CURRENT_SOURCE_DIR}/../tools/get-ffmpeg-dev.ps1" ${FFMPEG_ARGS}
    OUTPUT_VARIABLE FFMPEG_DIR OUTPUT_STRIP_TRAILING_WHITESPACE
    ENCODING UTF-8 COMMAND_ERROR_IS_FATAL ANY)
endif()
file(TO_CMAKE_PATH "${FFMPEG_DIR}" FFMPEG_DIR)
set(FFMPEG_DLLS)
foreach(component IN ITEMS avcodec avformat avutil swscale swresample)
  file(GLOB dll "${FFMPEG_DIR}/bin/${component}-*.dll")
  list(LENGTH dll count)
  if(NOT count EQUAL 1 OR NOT EXISTS "${FFMPEG_DIR}/lib/${component}.lib"
     OR NOT EXISTS "${FFMPEG_DIR}/include/lib${component}/${component}.h")
    message(FATAL_ERROR "Missing or ambiguous ${component} in '${FFMPEG_DIR}'. Set FFMPEG_DIR to a shared FFmpeg SDK.")
  endif()
  list(APPEND FFMPEG_DLLS ${dll})
endforeach()
file(WRITE "${CMAKE_BINARY_DIR}/ffmpeg-dir.txt" "${FFMPEG_DIR}\n")
add_library(ffmpeg INTERFACE)
target_include_directories(ffmpeg INTERFACE ${FFMPEG_DIR}/include)
target_link_libraries(ffmpeg INTERFACE ${FFMPEG_DIR}/lib/avcodec.lib ${FFMPEG_DIR}/lib/avformat.lib
                                       ${FFMPEG_DIR}/lib/avutil.lib ${FFMPEG_DIR}/lib/swscale.lib ${FFMPEG_DIR}/lib/swresample.lib)

# ---------------------------------------------------------------------------------------------
# The app. Use the same artwork as the phone and the same version in
# Explorer, the application manifest and the name of the release archive.
enable_language(RC)
set(DRAWABLE ${CMAKE_CURRENT_SOURCE_DIR}/../android/app/src/main/res/drawable)
set(MAKE_ICON ${CMAKE_CURRENT_SOURCE_DIR}/../tools/make-pc-icon.ps1)
set(ICON_FILE ${CMAKE_CURRENT_BINARY_DIR}/WirelessCam.ico)
set(APP_RC ${CMAKE_CURRENT_BINARY_DIR}/WirelessCam.rc)
add_custom_command(OUTPUT ${ICON_FILE}
  COMMAND powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File ${MAKE_ICON} -OutputFile ${ICON_FILE}
  DEPENDS ${MAKE_ICON} ${DRAWABLE}/ic_launcher_foreground.xml ${DRAWABLE}/ic_launcher_background.xml
  VERBATIM)
configure_file(app/WirelessCam.rc.in ${APP_RC} @ONLY)
configure_file(app/app.manifest ${CMAKE_CURRENT_BINARY_DIR}/app.manifest @ONLY)
set_source_files_properties(${APP_RC} PROPERTIES OBJECT_DEPENDS "${ICON_FILE}")
add_library(wcam_screen STATIC
  screen/Motion.h screen/Motion.cpp
  screen/Sound.h screen/Sound.cpp
  screen/Texture.h screen/Texture.cpp
  screen/Video.h screen/Video.cpp
  screen/Recorder.h screen/Recorder.cpp
  screen/Render.cpp)
target_link_libraries(wcam_screen PUBLIC wcam_ui ffmpeg windowsapp)
add_executable(WirelessCam WIN32
  app/main.cpp
  app/CodexPanel.h app/CodexPanel.cpp
  app/Json.h app/Json.cpp
  app/AppModel.h app/AppModel.cpp
  app/CoreLink.h app/CoreLink.cpp
  app/DemoPhone.h app/DemoPhone.cpp
  app/Dialogs.h app/Dialogs.cpp
  app/Panel.h app/Panel.cpp
  app/FilesPanel.h app/FilesPanel.cpp
  app/PreviewPanel.h app/PreviewPanel.cpp
  app/SourceMonitor.h app/SourceMonitor.cpp
  app/PromptPanel.h app/PromptPanel.cpp
  app/PromptLayout.h app/PromptLayout.cpp
  app/ControlPanel.h app/ControlPanel.cpp
  app/TimelinePanel.h app/TimelinePanel.cpp
  app/ClipPanel.h app/ClipPanel.cpp
  app/Workspace.h app/Workspace.cpp
  app/ScreenPanel.h app/ScreenPanel.cpp app/ScreenControls.cpp
  app/ScreenSetup.cpp app/ScreenView.cpp app/ScreenEdit.cpp app/ScreenCurveView.cpp
  app/DemoScene.h app/DemoScene.cpp
  app/MeterPanel.h app/MeterPanel.cpp
  app/MainWindow.h app/MainWindow.cpp
  app/Script.h app/Script.cpp
  app/Transfers.h app/Transfers.cpp
  app/Editor.h app/Editor.cpp
  media/PreviewDecoder.h media/PreviewDecoder.cpp
  media/Merger.h media/Merger.cpp
  media/Wave.h media/MediaInfo.h media/MediaInfo.cpp
  media/Thumbnails.h media/Thumbnails.cpp
  media/Exporter.h media/Exporter.cpp
  media/MfCheck.h media/MfCheck.cpp
  media/SoundReader.h media/SoundReader.cpp
  media/ScrubCache.h media/ScrubCache.cpp
  media/Player.h media/Player.cpp
  ${APP_RC} ${CMAKE_CURRENT_BINARY_DIR}/app.manifest)
target_link_libraries(WirelessCam PRIVATE wcam_screen wcam_ui wcam_core ffmpeg bcrypt windowsapp)
set_target_properties(WirelessCam PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
add_custom_command(TARGET WirelessCam POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${FFMPEG_DLLS} $<TARGET_FILE_DIR:WirelessCam>
  COMMENT "Copying the FFmpeg DLLs" VERBATIM)

# Explicit QA target. No network client or microphone is started in these tests.
add_executable(WirelessCamChecks EXCLUDE_FROM_ALL
  tests/StateTests.cpp app/AppModel.cpp app/Json.cpp app/Transfers.cpp app/PromptLayout.cpp
  media/Merger.cpp media/MediaInfo.cpp)
target_link_libraries(WirelessCamChecks PRIVATE wcam_ui wcam_core ffmpeg windowsapp)
add_dependencies(WirelessCamChecks WirelessCam)
add_executable(WirelessCamScreenChecks EXCLUDE_FROM_ALL
  tests/ScreenChecks.cpp app/Json.cpp app/DemoScene.cpp media/MediaInfo.cpp media/SoundReader.cpp)
target_link_libraries(WirelessCamScreenChecks PRIVATE wcam_screen)
add_dependencies(WirelessCamScreenChecks WirelessCam)
add_dependencies(WirelessCamChecks WirelessCamScreenChecks)
