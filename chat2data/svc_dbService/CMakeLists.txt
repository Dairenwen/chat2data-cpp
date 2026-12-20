find_package(SQLite3 3.37 REQUIRED)
find_package(gflags CONFIG REQUIRED)
find_path(MYSQL_CLIENT_INCLUDE_DIR NAMES mysql.h PATH_SUFFIXES mysql)
find_library(MYSQL_CLIENT_LIBRARY NAMES mysqlclient)
if(NOT MYSQL_CLIENT_INCLUDE_DIR OR NOT MYSQL_CLIENT_LIBRARY)
    message(FATAL_ERROR "需要 MySQL C 客户端头文件和 libmysqlclient")
endif()

add_library(db_driver STATIC
    dbDriver/databaseFlags.cpp
    dbDriver/databaseSchema.cpp
    dbDriver/databaseFactory.cpp
    dbDriver/mysqlDatabase.cpp
    dbDriver/sqliteDatabase.cpp
)
set_target_properties(db_driver PROPERTIES CXX_EXTENSIONS OFF)
target_compile_features(db_driver PUBLIC cxx_std_17)
target_include_directories(db_driver PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/dbDriver"
    PRIVATE "${MYSQL_CLIENT_INCLUDE_DIR}" "${PROJECT_SOURCE_DIR}/common")
target_link_libraries(db_driver PRIVATE "${MYSQL_CLIENT_LIBRARY}" SQLite::SQLite3 gflags chat2data_common)

include("${BREEZEKIT_SOURCE_DIR}/cmake/dependencies/fdfs.cmake")
include("${BREEZEKIT_SOURCE_DIR}/cmake/dependencies/rpc.cmake")
include("${BREEZEKIT_SOURCE_DIR}/cmake/dependencies/etcd.cmake")

add_library(db_service_rpc STATIC
    dbService/dbBusiness.cpp
    dbService/dbConnMgr.cpp
    dbService/dbExcel.cpp
    dbService/dbServiceImpl.cpp
    dbService/dbSql.cpp
    "${BREEZEKIT_SOURCE_DIR}/source/BreezeFDFS.cpp"
    "${BREEZEKIT_SOURCE_DIR}/source/BreezeRPC.cpp"
)
set_target_properties(db_service_rpc PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(db_service_rpc PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/dbService"
    PRIVATE "${BREEZEKIT_SOURCE_DIR}/source")
target_link_libraries(db_service_rpc PUBLIC db_driver db_service_proto file_entities BreezeDep::brpc
    PRIVATE file_service_proto chat2data_common SQLite::SQLite3 BreezeDep::fdfsclient BreezeDep::fastcommon
            BreezeDep::leveldb OpenSSL::SSL OpenSSL::Crypto ZLIB::ZLIB gflags Threads::Threads ${CMAKE_DL_LIBS})

add_executable(db_service dbService/main.cpp dbService/dbServer.cpp
    "${BREEZEKIT_SOURCE_DIR}/source/BreezeEtcd.cpp"
    "${BREEZEKIT_SOURCE_DIR}/source/BreezeODB.cpp")
set_target_properties(db_service PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(db_service PRIVATE "${BREEZEKIT_SOURCE_DIR}/source")
target_link_libraries(db_service PRIVATE db_service_rpc chat2data_common gflags etcd-cpp-api Boost::boost
    BreezeDep::fdfsclient BreezeDep::fastcommon)

if(BUILD_TESTING)
    find_package(GTest REQUIRED)
    add_executable(db_service_test "${PROJECT_SOURCE_DIR}/tests/svc_dbService/dbService_test.cpp")
    set_target_properties(db_service_test PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_definitions(db_service_test PRIVATE DB_FILE_SCHEMA="${PROJECT_SOURCE_DIR}/data/sql/create_file_tables.sql")
    target_link_libraries(db_service_test PRIVATE db_service_rpc chat2data_common SQLite::SQLite3 gflags GTest::GTest)
    add_test(NAME db_service_sqlite COMMAND db_service_test --gtest_filter=DBSQLite.*)
    add_test(NAME db_service_mysql COMMAND db_service_test --gtest_filter=DBMySQL.* "${DB_TEST_FLAGS_ARG}")
    set_tests_properties(db_service_sqlite db_service_mysql PROPERTIES TIMEOUT 60)

    add_executable(db_driver_test "${PROJECT_SOURCE_DIR}/tests/svc_dbService/databaseDriver_test.cpp")
    set_target_properties(db_driver_test PROPERTIES CXX_EXTENSIONS OFF)
    target_include_directories(db_driver_test PRIVATE "${MYSQL_CLIENT_INCLUDE_DIR}")
    target_link_libraries(db_driver_test PRIVATE db_driver gflags GTest::GTest)
    add_test(NAME db_driver_sqlite_and_factory COMMAND db_driver_test --gtest_filter=DatabaseFactory.*:SQLiteDriver.*)
    set_tests_properties(db_driver_sqlite_and_factory PROPERTIES TIMEOUT 30)
endif()
