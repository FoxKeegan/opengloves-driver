cmake_minimum_required(VERSION "3.16")

# Solution
project("openglove")
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

# Deps
set(OPENVR_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/libraries/openvr/headers")
set(TINYGLTF_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/libraries/tinygltf")

set(SIZEOF_VOIDP ${CMAKE_SIZEOF_VOID_P})

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(PROCESSOR_ARCH "64")
elseif(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(PROCESSOR_ARCH "32")
endif()

if(WIN32)
    set(PLATFORM_NAME "win")
elseif(UNIX AND NOT APPLE)
    set(PLATFORM_NAME "linux")
elseif(APPLE)
    set(PLATFORM_NAME "osx")
endif()

execute_process(
    COMMAND git rev-parse --abbrev-ref HEAD
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE GIT_BRANCH
    OUTPUT_STRIP_TRAILING_WHITESPACE)

# Get the latest commit hash
execute_process(
    COMMAND git rev-parse HEAD
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE GIT_COMMIT_HASH
    OUTPUT_STRIP_TRAILING_WHITESPACE)

find_library(OPENVR_LIB openvr_api HINTS "${CMAKE_CURRENT_SOURCE_DIR}/libraries/openvr/lib/${PLATFORM_NAME}${PROCESSOR_ARCH}/" NO_DEFAULT_PATH )


set(DRIVER_NAME "openglove")
set(OPENGLOVE_PROJECT "driver_${DRIVER_NAME}")

if(NOT WIN32)
    # Statically link the C++ runtime when the static library is installed (Fedora/Nobara: libstdc++-static).
    include(CheckCXXSourceCompiles)
    set(CMAKE_REQUIRED_LINK_OPTIONS -static-libstdc++ -static-libgcc)
    check_cxx_source_compiles("#include <string>\nint main() { std::string s = \"x\"; return (int)s.size() - 1; }" OPENGLOVES_CAN_STATIC_LIBSTDCXX)
    unset(CMAKE_REQUIRED_LINK_OPTIONS)
    if(OPENGLOVES_CAN_STATIC_LIBSTDCXX)
        set(OPENGLOVES_STATIC_RUNTIME_FLAGS -static-libstdc++ -static-libgcc)
    else()
        message(WARNING "Static libstdc++ not available (install libstdc++-static). Building against the shared C++ runtime.")
        set(OPENGLOVES_STATIC_RUNTIME_FLAGS "")
    endif()
endif()

add_subdirectory("overlay")

file(GLOB_RECURSE HEADERS "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h")
file(GLOB_RECURSE SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")

# Platform specific implementations live in *_Win.cpp / *_Linux.cpp
if(WIN32)
    list(FILTER SOURCES EXCLUDE REGEX ".*_Linux\\.cpp$")
    list(FILTER HEADERS EXCLUDE REGEX ".*_Linux\\.h$")
else()
    list(FILTER SOURCES EXCLUDE REGEX ".*_Win\\.cpp$")
    list(FILTER HEADERS EXCLUDE REGEX ".*_Win\\.h$")
endif()

add_library("${OPENGLOVE_PROJECT}" SHARED "${HEADERS}" "${SOURCES}")

target_include_directories("${OPENGLOVE_PROJECT}" PUBLIC "${OPENVR_INCLUDE_DIR}" "${TINYGLTF_INCLUDE_DIR}")

target_include_directories("${OPENGLOVE_PROJECT}" PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include/")

if(WIN32)
    target_link_libraries("${OPENGLOVE_PROJECT}" PUBLIC "${OPENVR_LIB}" setupapi wsock32 ws2_32 bthprops)
else()
    # The driver only uses the openvr_driver.h interfaces handed to it by vrserver; it must not link libopenvr_api.
    find_package(Threads REQUIRED)
    target_link_libraries("${OPENGLOVE_PROJECT}" PRIVATE Threads::Threads ${CMAKE_DL_LIBS})

    # D-Bus headers are only needed for types; libdbus-1 itself is dlopen()ed at runtime (Bluetooth name lookup).
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(DBUS QUIET dbus-1)
    endif()
    if(DBUS_FOUND)
        target_include_directories("${OPENGLOVE_PROJECT}" PRIVATE ${DBUS_INCLUDE_DIRS})
        target_compile_definitions("${OPENGLOVE_PROJECT}" PRIVATE OPENGLOVES_HAVE_DBUS_HEADERS)
    else()
        message(WARNING "dbus-1 development headers not found: Bluetooth gloves will have to be configured by address instead of name")
    endif()

    # vrserver runs inside the Steam Linux Runtime and loads many drivers into one process:
    #  - don't export anything but HmdDriverFactory (avoids symbol clashes, e.g. tinygltf/json in other drivers)
    #  - carry our own C++ runtime so we don't depend on the container's libstdc++ version
    set_target_properties("${OPENGLOVE_PROJECT}" PROPERTIES
        PREFIX ""
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON)
    target_link_options("${OPENGLOVE_PROJECT}" PRIVATE ${OPENGLOVES_STATIC_RUNTIME_FLAGS} -Wl,--no-undefined -Wl,--exclude-libs,ALL)
endif()

target_compile_definitions("${OPENGLOVE_PROJECT}" PRIVATE
    "-DGIT_COMMIT_HASH=\"${GIT_COMMIT_HASH}\"")

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/include" PREFIX "Header Files" FILES ${HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/src" PREFIX "Source Files" FILES ${SOURCES})
set_property(TARGET "${OPENGLOVE_PROJECT}" PROPERTY CXX_STANDARD 20)


# Copy driver assets to output folder
add_custom_command(
        TARGET ${OPENGLOVE_PROJECT}
        PRE_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${CMAKE_SOURCE_DIR}/${DRIVER_NAME}
        $<TARGET_FILE_DIR:${OPENGLOVE_PROJECT}>/${DRIVER_NAME}
)

if(NOT WIN32)
    add_custom_command(
            TARGET ${OPENGLOVE_PROJECT}
            POST_BUILD
            COMMAND ${CMAKE_COMMAND} -DSETTINGS_FILE=$<TARGET_FILE_DIR:${OPENGLOVE_PROJECT}>/${DRIVER_NAME}/resources/settings/default.vrsettings
            -P ${CMAKE_SOURCE_DIR}/cmake/LinuxDefaultSettings.cmake
    )

    # Bluetooth helper: lists devices BlueZ knows, to find the glove's name/address
    add_executable(opengloves_bt_list tools/src/bt_list.cpp src/Communication/BluezDevices_Linux.cpp)
    target_include_directories(opengloves_bt_list PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/")
    target_link_libraries(opengloves_bt_list PRIVATE ${CMAKE_DL_LIBS})
    if(DBUS_FOUND)
        target_include_directories(opengloves_bt_list PRIVATE ${DBUS_INCLUDE_DIRS})
        target_compile_definitions(opengloves_bt_list PRIVATE OPENGLOVES_HAVE_DBUS_HEADERS)
    endif()
    set_property(TARGET opengloves_bt_list PROPERTY CXX_STANDARD 20)
endif()

# Copy dll to output folder
add_custom_command(
        TARGET ${OPENGLOVE_PROJECT}
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy
        $<TARGET_FILE:${OPENGLOVE_PROJECT}>
        $<TARGET_FILE_DIR:${OPENGLOVE_PROJECT}>/${DRIVER_NAME}/bin/${PLATFORM_NAME}${PROCESSOR_ARCH}/$<TARGET_FILE_NAME:${OPENGLOVE_PROJECT}>
)

# Headless test host that loads the driver like vrserver does (see tests/README.md)
if(NOT WIN32)
    option(OPENGLOVES_BUILD_TESTS "Build the mock vrserver test host" ON)
    if(OPENGLOVES_BUILD_TESTS)
        add_executable(mock_vrserver tests/mock_vrserver.cpp)
        target_include_directories(mock_vrserver PRIVATE "${OPENVR_INCLUDE_DIR}" "${TINYGLTF_INCLUDE_DIR}")
        target_link_libraries(mock_vrserver PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
        set_property(TARGET mock_vrserver PROPERTY CXX_STANDARD 20)
        add_dependencies(mock_vrserver "${OPENGLOVE_PROJECT}" openglove_overlay)
    endif()
endif()
