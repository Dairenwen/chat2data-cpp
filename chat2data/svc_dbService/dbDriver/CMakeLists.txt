if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.16)
    project(chat2data_db_driver LANGUAGES CXX)
    include(CTest)
endif()

find_package(SQLite3 3.37 REQUIRED)
find_package(gflags CONFIG REQUIRED)
find_path(MYSQL_CLIENT_INCLUDE_DIR NAMES mysql.h PATH_SUFFIXES mysql)
find_library(MYSQL_CLIENT_LIBRARY NAMES mysqlclient)
if(NOT MYSQL_CLIENT_INCLUDE_DIR OR NOT MYSQL_CLIENT_LIBRARY)
    message(FATAL_ERROR "需要 MySQL C 客户端头文件和 libmysqlclient")
endif()

add_library(db_driver STATIC
    databaseFlags.cpp
    databaseSchema.cpp
    databaseFactory.cpp
    mysqlDatabase.cpp
    sqliteDatabase.cpp
)
set_target_properties(db_driver PROPERTIES CXX_EXTENSIONS OFF)
target_compile_features(db_driver PUBLIC cxx_std_17)
target_include_directories(db_driver PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
    PRIVATE "${MYSQL_CLIENT_INCLUDE_DIR}" ../../common)
target_link_libraries(db_driver PRIVATE "${MYSQL_CLIENT_LIBRARY}" SQLite::SQLite3 gflags)
if(TARGET chat2data_common)
    target_link_libraries(db_driver PRIVATE chat2data_common)
endif()

if(BUILD_TESTING)
    find_package(GTest REQUIRED)
    add_executable(db_driver_test ../../tests/svc_dbService/databaseDriver_test.cpp)
    set_target_properties(db_driver_test PROPERTIES CXX_EXTENSIONS OFF)
    target_include_directories(db_driver_test PRIVATE "${MYSQL_CLIENT_INCLUDE_DIR}")
    target_link_libraries(db_driver_test PRIVATE db_driver gflags GTest::GTest)
    add_test(NAME db_driver_sqlite_and_factory COMMAND db_driver_test --gtest_filter=DatabaseFactory.*:SQLiteDriver.*)
    set_tests_properties(db_driver_sqlite_and_factory PROPERTIES TIMEOUT 30)
endif()
