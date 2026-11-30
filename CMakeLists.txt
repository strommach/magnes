cmake_minimum_required(VERSION 3.16)
project(magnes VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

include(GNUInstallDirs)

option(MAGNES_BUILD_TESTS "Build magnes unit and integration tests" ON)
option(MAGNES_ENABLE_SANITIZERS "Enable ASan and UBSan" OFF)

# Build vendored libeditcore without its own tests by default
set(EDITCORE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(EDITCORE_BUILD_BENCH OFF CACHE BOOL "" FORCE)
add_subdirectory(vendor/editcore EXCLUDE_FROM_ALL)

# Build vendored librigel (core + portable fs layer, excluding CLI main.c)
add_library(rigel STATIC
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/rigel/src/rigel_literal.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/rigel/src/rigel_regex.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/rigel/src/rigel_core.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/rigel/src/rigel_fs.c"
)
target_include_directories(rigel
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/vendor/rigel/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/vendor/rigel/src"
)
target_compile_definitions(rigel PRIVATE _POSIX_C_SOURCE=200809L)
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(rigel PRIVATE
        -pedantic -Wall -Wextra -Werror -Wshadow -Wconversion
        -Wstrict-prototypes -Wmissing-prototypes
    )
    if(MAGNES_ENABLE_SANITIZERS)
        target_compile_options(rigel PRIVATE
            -fsanitize=address,undefined -fno-omit-frame-pointer
        )
    endif()
endif()

# Locate LuaJIT (via pkg-config, with Homebrew/standard prefix fallback)
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(LUAJIT QUIET IMPORTED_TARGET luajit)
endif()

if(TARGET PkgConfig::LUAJIT)
    add_library(magnes_luajit INTERFACE)
    target_link_libraries(magnes_luajit INTERFACE PkgConfig::LUAJIT)
    target_compile_definitions(magnes_luajit INTERFACE MAG_HAS_LUAJIT=1)
    set(MAGNES_LUA_TARGET magnes_luajit)
else()
    find_path(LUAJIT_INCLUDE_DIR
        NAMES lua.h luajit.h
        PATH_SUFFIXES luajit-2.1 luajit-2.0
        HINTS /opt/homebrew/opt/luajit/include /usr/local/opt/luajit/include
    )
    find_library(LUAJIT_LIBRARY
        NAMES luajit-5.1 luajit
        HINTS /opt/homebrew/opt/luajit/lib /usr/local/opt/luajit/lib
    )
    if(NOT LUAJIT_INCLUDE_DIR OR NOT LUAJIT_LIBRARY)
        message(FATAL_ERROR "LuaJIT not found. Install luajit (e.g. 'brew install luajit').")
    endif()
    add_library(magnes_luajit INTERFACE)
    target_include_directories(magnes_luajit SYSTEM INTERFACE "${LUAJIT_INCLUDE_DIR}")
    target_link_libraries(magnes_luajit INTERFACE "${LUAJIT_LIBRARY}")
    target_compile_definitions(magnes_luajit INTERFACE MAG_HAS_LUAJIT=1)
    set(MAGNES_LUA_TARGET magnes_luajit)
endif()

# Shared compiler flags for magnes targets
function(magnes_configure_target target_name)
    target_compile_definitions(${target_name} PRIVATE _POSIX_C_SOURCE=200809L)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(${target_name} PRIVATE
            -pedantic -Wall -Wextra -Werror -Wshadow -Wconversion
            -Wstrict-prototypes -Wmissing-prototypes
        )
        if(MAGNES_ENABLE_SANITIZERS)
            target_compile_options(${target_name} PRIVATE
                -fsanitize=address,undefined -fno-omit-frame-pointer
            )
            target_link_options(${target_name} PRIVATE
                -fsanitize=address,undefined
            )
        endif()
    endif()
endfunction()

file(GLOB MAGNES_ALL_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c")
set(MAGNES_LIB_SOURCES ${MAGNES_ALL_SOURCES})
list(REMOVE_ITEM MAGNES_LIB_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/main.c")

add_library(magnes_core STATIC ${MAGNES_LIB_SOURCES})
target_include_directories(magnes_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/iridium"
)
target_compile_definitions(magnes_core PRIVATE
    MAG_RUNTIME_DIR="${CMAKE_INSTALL_FULL_DATADIR}/magnes/runtime"
)
target_link_libraries(magnes_core PUBLIC editcore rigel ${MAGNES_LUA_TARGET})
if(UNIX AND NOT APPLE)
    target_link_libraries(magnes_core PUBLIC m dl)
endif()
magnes_configure_target(magnes_core)

add_executable(mag "${CMAKE_CURRENT_SOURCE_DIR}/src/main.c")
target_link_libraries(mag PRIVATE magnes_core)
magnes_configure_target(mag)

install(TARGETS mag RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/runtime/default_init.lua"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/magnes/runtime")

if(MAGNES_BUILD_TESTS)
    enable_testing()
    file(GLOB MAGNES_TESTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_*.c")
    foreach(test_src ${MAGNES_TESTS})
        get_filename_component(test_name ${test_src} NAME_WE)
        add_executable(${test_name} ${test_src})
        target_include_directories(${test_name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
        target_link_libraries(${test_name} PRIVATE magnes_core)
        magnes_configure_target(${test_name})
        add_test(NAME ${test_name} COMMAND ${test_name}
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    endforeach()
endif()
