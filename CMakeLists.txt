cmake_minimum_required(VERSION 3.16 FATAL_ERROR)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

project(uloghaul VERSION 1.0.0 LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")

add_compile_options(-Wall -Wextra -Werror -Wpedantic -Wunused)

find_package(OpenSSL 3.0.2 REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(Threads REQUIRED)

message(STATUS "OpenSSL version: ${OPENSSL_VERSION}")
message(STATUS "SQLite3 version: ${SQLite3_VERSION}")

list(APPEND CMAKE_PREFIX_PATH "/usr/local/MAVSDK/install")
find_package(MAVSDK REQUIRED)

include(FetchContent)

FetchContent_Declare(
    httplib
    GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git
    GIT_TAG        v0.18.3
    GIT_SHALLOW    TRUE
)

FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG        v3.11.3
    GIT_SHALLOW    TRUE
)

FetchContent_Declare(
    tomlplusplus
    GIT_REPOSITORY https://github.com/marzer/tomlplusplus.git
    GIT_TAG        v3.4.0
    GIT_SHALLOW    TRUE
)

FetchContent_MakeAvailable(httplib nlohmann_json tomlplusplus)

add_executable(${PROJECT_NAME}
    src/main.cpp
    src/ApiServer.cpp
    src/Config.cpp
    src/FtpListClient.cpp
    src/FtpLogFetcher.cpp
    src/Log.cpp
    src/LogDatabase.cpp
    src/UlogHaul.cpp
    src/Sqlite.cpp
    src/StatusBoard.cpp
    src/UploadTarget.cpp)

target_compile_definitions(${PROJECT_NAME} PRIVATE CPPHTTPLIB_OPENSSL_SUPPORT)

target_include_directories(${PROJECT_NAME} PRIVATE src)
target_include_directories(${PROJECT_NAME} SYSTEM PRIVATE
    ${httplib_SOURCE_DIR}
    ${nlohmann_json_SOURCE_DIR}/single_include
    ${tomlplusplus_SOURCE_DIR}/include
    ${SQLite3_INCLUDE_DIRS})

target_link_libraries(${PROJECT_NAME}
    Threads::Threads
    OpenSSL::SSL
    OpenSSL::Crypto
    MAVSDK::mavsdk
    ${SQLite3_LIBRARIES})

option(BUILD_TESTING "Build the tests" OFF)
if(BUILD_TESTING)
    enable_testing()
    add_executable(test_log_database
        tests/test_log_database.cpp
        src/Log.cpp
        src/LogDatabase.cpp
        src/Sqlite.cpp)
    target_include_directories(test_log_database PRIVATE src)
    target_include_directories(test_log_database SYSTEM PRIVATE ${SQLite3_INCLUDE_DIRS})
    target_link_libraries(test_log_database Threads::Threads ${SQLite3_LIBRARIES})
    add_test(NAME log_database COMMAND test_log_database)
endif()
