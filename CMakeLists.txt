cmake_minimum_required(VERSION 3.21)

project(lag VERSION 0.1.0 LANGUAGES CXX)

# Where LAG looks for new versions. Forks: point this at your own repository.
set(LAG_UPDATE_URL "https://github.com/Hale-Software/lag" CACHE STRING "GitHub repository to update from")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
  add_compile_options(/W3 /utf-8)
  add_compile_definitions(NOMINMAX)
endif()

find_package(SDL3 CONFIG REQUIRED)
find_package(Threads REQUIRED)

set(CMAKE_PREFIX_PATH "C:/Qt/6.11.1/msvc2022_64")

add_executable(lag WIN32)

target_sources(
    lag PRIVATE
    src/main.cpp
    src/options.cpp
    src/options.h
    src/player.cpp
    src/player.h
    src/plugins.cpp
    src/plugins.h
    src/sdl_interface.cpp
    src/sdl_interface.h
    src/updater.cpp
    src/updater.h
    src/web.cpp
    src/web.h
    api/lag_plugin.h
    api/lag_time.h
)

target_include_directories(lag PRIVATE api)
target_compile_definitions(lag PRIVATE LAG_VERSION="${PROJECT_VERSION}" LAG_UPDATE_URL="${LAG_UPDATE_URL}")

target_link_libraries(lag PRIVATE SDL3::SDL3 Threads::Threads ${CMAKE_DL_LIBS})

if(WIN32)
    enable_language(RC)
    target_sources(lag PRIVATE assets/lag.rc)
    target_link_libraries(lag PRIVATE winhttp bcrypt)
endif()

# add_plugin(foo) builds plugins/foo/foo_plugin.cpp into <build>/plugins/foo/foo_plugin.dll
function(add_plugin name)
  add_library(${name}_plugin MODULE plugins/${name}/${name}_plugin.cpp)
  target_include_directories(${name}_plugin PRIVATE api)
  set_target_properties(${name}_plugin PROPERTIES
    PREFIX ""
    CXX_VISIBILITY_PRESET hidden
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/${name}")
  add_dependencies(lag ${name}_plugin)  # build plugins whenever the player is built
endfunction()

add_plugin(wav)

add_plugin(console)
target_link_libraries(console_plugin PRIVATE Threads::Threads)

add_plugin(ffmpeg)
unset(FFMPEG_FOUND CACHE)
find_package(FFMPEG REQUIRED)
target_include_directories(ffmpeg_plugin PRIVATE ${FFMPEG_INCLUDE_DIRS})
target_link_directories(ffmpeg_plugin PRIVATE ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(ffmpeg_plugin PRIVATE ${FFMPEG_LIBRARIES})

# The Qt interface is optional: without Qt you get the plain SDL window.
find_package(Qt6 QUIET COMPONENTS Widgets OpenGLWidgets)
if(Qt6_FOUND)
  message(STATUS "Qt ${Qt6_VERSION} found: building the Qt interface")
  add_plugin(qt)
  target_link_libraries(qt_plugin PRIVATE Qt6::Widgets Qt6::OpenGLWidgets)
  qt_add_resources(qt_plugin "icons" PREFIX "/icons" BASE assets FILES assets/lag_32.png assets/lag_256.png)
  if(WIN32)
    # Copy the Qt DLLs and Qt's own plugins next to ours.
    find_program(WINDEPLOYQT windeployqt HINTS "${Qt6_DIR}/../../../bin" REQUIRED)
    add_custom_command(TARGET qt_plugin POST_BUILD
      COMMAND "${WINDEPLOYQT}" --no-translations --no-compiler-runtime "$<TARGET_FILE:qt_plugin>"
      VERBATIM)
  endif()
else()
  message(STATUS "Qt 6 not found: skipping the Qt interface (set CMAKE_PREFIX_PATH to your Qt folder)")
endif()

# Release package: "cpack" in the build folder writes lag-windows-x64.zip and its
# .sha256. The updater looks for exactly those two names on the newest release.
if(WIN32)
  install(TARGETS lag RUNTIME DESTINATION .)
  install(FILES $<TARGET_RUNTIME_DLLS:lag> DESTINATION .)
  install(DIRECTORY "${CMAKE_BINARY_DIR}/plugins" DESTINATION . FILES_MATCHING PATTERN "*.dll")
  install(FILES LICENSE.txt DESTINATION .)
  set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION .)
  include(InstallRequiredSystemLibraries)  # the Visual C++ runtime

  set(CPACK_GENERATOR ZIP)
  set(CPACK_PACKAGE_FILE_NAME lag-windows-x64)
  set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY OFF)
  set(CPACK_PACKAGE_CHECKSUM SHA256)
  include(CPack)
endif()
