cmake_minimum_required(VERSION 3.14)
project(runner LANGUAGES CXX)

# Define the application target. To change its name, change BINARY_NAME in the
# top-level CMakeLists.txt, not the value here, or `flutter run` will no longer
# work.
#
# Any new source files that you add to the application should be added here.
add_executable(${BINARY_NAME} WIN32
  "flutter_window.cpp"
  "farlink_native_plugin.cpp"
  "main.cpp"
  "windows_input_startup.cpp"
  "utils.cpp"
  "win32_window.cpp"
  "${FLUTTER_MANAGED_DIR}/generated_plugin_registrant.cc"
  "Runner.rc"
  "runner.exe.manifest"
)

# Apply the standard set of build settings. This can be removed for applications
# that need different build settings.
apply_standard_settings(${BINARY_NAME})

# Add preprocessor definitions for the build version.
# ProductVersion must identify the exact release. Keep numeric resource fields separate.
if(NOT "$ENV{ASSET_VERSION}" STREQUAL "")
  set(FLUTTER_VERSION "$ENV{ASSET_VERSION}")
endif()
target_compile_definitions(${BINARY_NAME} PRIVATE "FLUTTER_VERSION=\"${FLUTTER_VERSION}\"")
target_compile_definitions(${BINARY_NAME} PRIVATE "FLUTTER_VERSION_MAJOR=${FLUTTER_VERSION_MAJOR}")
target_compile_definitions(${BINARY_NAME} PRIVATE "FLUTTER_VERSION_MINOR=${FLUTTER_VERSION_MINOR}")
target_compile_definitions(${BINARY_NAME} PRIVATE "FLUTTER_VERSION_PATCH=${FLUTTER_VERSION_PATCH}")
target_compile_definitions(${BINARY_NAME} PRIVATE "FLUTTER_VERSION_BUILD=${FLUTTER_VERSION_BUILD}")

# Disable Windows macros that collide with C++ standard library functions.
target_compile_definitions(${BINARY_NAME} PRIVATE "NOMINMAX")

# Add dependency libraries and include directories. Add any application-specific
# dependencies here.
target_link_libraries(${BINARY_NAME} PRIVATE flutter flutter_wrapper_app flutter_wrapper_plugin)
target_link_libraries(${BINARY_NAME} PRIVATE "dwmapi.lib" "Advapi32.lib" "Shell32.lib" "Ole32.lib" "Propsys.lib" "d3d11.lib" "dxgi.lib" "dcomp.lib" "imm32.lib")
target_include_directories(${BINARY_NAME} PRIVATE "${FARLINK_REPO_ROOT}/apps/desktop/src")
target_include_directories(${BINARY_NAME} PRIVATE "${CMAKE_SOURCE_DIR}")
target_include_directories(${BINARY_NAME} PRIVATE "${FARLINK_CORE_INCLUDE_DIR}")
target_link_libraries(${BINARY_NAME} PRIVATE "${FARLINK_CORE_LIBRARY}")

# Local core-only builds remain portable. The release job builds and verifies
# all Windows helpers. Install-time copies also pick up rebuilt service binaries
# when the Flutter executable itself did not need relinking.
foreach(FARLINK_HELPER IN ITEMS farlink_service.exe farlink_session_helper.exe farlink_privacy_cursor_helper.exe farlink_gamepad_reader.exe)
  install(FILES "${FARLINK_CORE_DIR}/${FARLINK_HELPER}"
    DESTINATION "$<TARGET_FILE_DIR:${BINARY_NAME}>" COMPONENT Runtime OPTIONAL)
endforeach()
set(FARLINK_USBMMIDD_DIR "${FARLINK_CORE_DIR}/usbmmidd_v2")
if(EXISTS "${FARLINK_USBMMIDD_DIR}")
  install(DIRECTORY "${FARLINK_USBMMIDD_DIR}"
    DESTINATION "$<TARGET_FILE_DIR:${BINARY_NAME}>" COMPONENT Runtime)
endif()
set(FARLINK_VIRTUAL_KEYBOARD_DIR "${FARLINK_CORE_DIR}/virtual_keyboard")
if(EXISTS "${FARLINK_VIRTUAL_KEYBOARD_DIR}")
  install(DIRECTORY "${FARLINK_VIRTUAL_KEYBOARD_DIR}"
    DESTINATION "$<TARGET_FILE_DIR:${BINARY_NAME}>" COMPONENT Runtime)
endif()
foreach(FARLINK_RUNTIME_DLL IN LISTS FARLINK_CORE_RUNTIME_DLLS)
  add_custom_command(TARGET ${BINARY_NAME} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${FARLINK_RUNTIME_DLL}" "$<TARGET_FILE_DIR:${BINARY_NAME}>"
    VERBATIM)
endforeach()

# Opt-in portable conversion/buffer regression and CPU benchmark.
add_executable(farlink_native_texture_test EXCLUDE_FROM_ALL
  "tests/farlink_native_texture_test.cpp"
)
apply_standard_settings(farlink_native_texture_test)
target_include_directories(farlink_native_texture_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

add_executable(farlink_remote_frame_test EXCLUDE_FROM_ALL
  "tests/farlink_remote_frame_test.cpp"
)
apply_standard_settings(farlink_remote_frame_test)
target_compile_definitions(farlink_remote_frame_test PRIVATE NOMINMAX)
target_include_directories(farlink_remote_frame_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}" "${FARLINK_CORE_INCLUDE_DIR}")
target_link_libraries(farlink_remote_frame_test PRIVATE Ole32 Windowscodecs d3d11)

# Run the Flutter tool portions of the build. This must not be removed.
add_dependencies(${BINARY_NAME} flutter_assemble)
