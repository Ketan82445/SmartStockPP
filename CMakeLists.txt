cmake_minimum_required(VERSION 3.20)

# Auto-detect vcpkg manifest toolchain from VCPKG_ROOT or standard user home install.
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    set(_vcpkg_candidates)
    if(DEFINED ENV{VCPKG_ROOT})
        list(APPEND _vcpkg_candidates "$ENV{VCPKG_ROOT}")
    endif()
    if(DEFINED ENV{HOME})
        list(APPEND _vcpkg_candidates "$ENV{HOME}/vcpkg")
    endif()
    if(DEFINED ENV{USERPROFILE})
        file(TO_CMAKE_PATH "$ENV{USERPROFILE}" _userprofile_cmake)
        list(APPEND _vcpkg_candidates "${_userprofile_cmake}/vcpkg")
    endif()
    foreach(_vcpkg_dir IN LISTS _vcpkg_candidates)
        if(EXISTS "${_vcpkg_dir}/scripts/buildsystems/vcpkg.cmake")
            set(CMAKE_TOOLCHAIN_FILE "${_vcpkg_dir}/scripts/buildsystems/vcpkg.cmake"
                CACHE STRING "vcpkg toolchain file")
            break()
        endif()
    endforeach()
endif()

project(SmartStockPP VERSION 2.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Works both with vcpkg (unofficial-sqlite3) and system-installed SQLite3.
find_package(unofficial-sqlite3 CONFIG QUIET)
if(TARGET unofficial::sqlite3::sqlite3)
    set(SMARTSTOCK_SQLITE_TARGET unofficial::sqlite3::sqlite3)
else()
    find_package(SQLite3 REQUIRED)
    set(SMARTSTOCK_SQLITE_TARGET SQLite::SQLite3)
endif()

function(smartstock_set_warnings target_name)
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(${target_name} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

add_library(smartstock_core
    src/database.cpp
    src/services.cpp
    src/intelligence.cpp
)
target_include_directories(smartstock_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(smartstock_core PUBLIC ${SMARTSTOCK_SQLITE_TARGET})
target_compile_definitions(smartstock_core PRIVATE SMARTSTOCK_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
smartstock_set_warnings(smartstock_core)

add_executable(smartstock src/main.cpp)
target_link_libraries(smartstock PRIVATE smartstock_core)
smartstock_set_warnings(smartstock)

add_executable(smartstock_tests tests/test_main.cpp)
target_link_libraries(smartstock_tests PRIVATE smartstock_core)
smartstock_set_warnings(smartstock_tests)

enable_testing()
add_test(NAME smartstock_tests COMMAND smartstock_tests)
