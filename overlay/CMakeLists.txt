cmake_minimum_required (VERSION 3.16)


# Add source to this project's executable.
if(WIN32)
    add_executable (openglove_overlay WIN32 "main.cpp" "main.h")
else()
    add_executable (openglove_overlay "main.cpp" "main.h")
endif()

target_include_directories("openglove_overlay" PUBLIC "${OPENVR_INCLUDE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../include")
target_link_libraries("openglove_overlay" PUBLIC "${OPENVR_LIB}")
set_property(TARGET openglove_overlay PROPERTY CXX_STANDARD 20)

if(WIN32)
    set(OPENVR_RUNTIME_LIB "${PROJECT_SOURCE_DIR}/libraries/openvr/bin/win64/openvr_api.dll")
else()
    find_package(Threads REQUIRED)
    target_link_libraries("openglove_overlay" PRIVATE Threads::Threads)
    # find libopenvr_api.so next to the executable; static C++ runtime for the same reason as the driver
    set_target_properties(openglove_overlay PROPERTIES BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
    target_link_options(openglove_overlay PRIVATE ${OPENGLOVES_STATIC_RUNTIME_FLAGS})
    set(OPENVR_RUNTIME_LIB "${PROJECT_SOURCE_DIR}/libraries/openvr/bin/linux64/libopenvr_api.so")
endif()

add_custom_command(TARGET openglove_overlay POST_BUILD
COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${OPENVR_RUNTIME_LIB}"
    $<TARGET_FILE_DIR:openglove_overlay>)

add_custom_command(
    TARGET openglove_overlay
    POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:${OPENGLOVE_PROJECT}>/${DRIVER_NAME}/bin/${PLATFORM_NAME}${PROCESSOR_ARCH}
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:openglove_overlay> "${OPENVR_RUNTIME_LIB}"
    $<TARGET_FILE_DIR:${OPENGLOVE_PROJECT}>/${DRIVER_NAME}/bin/${PLATFORM_NAME}${PROCESSOR_ARCH}
)
