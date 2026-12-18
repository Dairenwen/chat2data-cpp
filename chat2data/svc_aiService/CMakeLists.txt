include("${BREEZEKIT_SOURCE_DIR}/cmake/dependencies/rpc.cmake")
include("${BREEZEKIT_SOURCE_DIR}/cmake/dependencies/etcd.cmake")

set(MODELBRIDGE_SOURCE_DIR "${PROJECT_SOURCE_DIR}/../../libSource/ModelBridge" CACHE PATH "ModelBridge checkout")

function(add_ai_modelbridge)
    # SDK 与网关使用各自的 HTTP 头文件，SDK 使用随发布包固定的版本。
    set(archive "${MODELBRIDGE_SOURCE_DIR}/Release/ModelBridge-source.tar.gz")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${archive}")
    set(HTTPLIB_INCLUDE_DIR "${CMAKE_CURRENT_BINARY_DIR}/ModelBridge-source/third_party/cpp-httplib")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E tar xzf "${archive}"
                    ModelBridge-source/third_party/cpp-httplib/httplib.h
                    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
                    RESULT_VARIABLE extract_status)
    if(NOT extract_status STREQUAL "0")
        message(FATAL_ERROR "无法解包 ModelBridge 的 cpp-httplib 头文件")
    endif()
    # 开发容器的包配置会重复声明 JsonCpp 目标，SDK 直接复用根项目找到的库。
    set(jsoncpp_DIR "${CMAKE_CURRENT_BINARY_DIR}/modelbridge-jsoncpp")
    file(WRITE "${jsoncpp_DIR}/jsoncppConfig.cmake" "set(jsoncpp_FOUND TRUE)\n")
    set(BUILD_TESTING OFF)
    add_subdirectory("${MODELBRIDGE_SOURCE_DIR}/SDK" "${CMAKE_CURRENT_BINARY_DIR}/modelbridge" EXCLUDE_FROM_ALL)
endfunction()
add_ai_modelbridge()

add_library(ai_service_rpc STATIC aiData.cpp aiPlan.cpp aiBusiness.cpp aiChat.cpp aiServiceImpl.cpp)
target_compile_features(ai_service_rpc PUBLIC cxx_std_17)
set_target_properties(ai_service_rpc PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(ai_service_rpc PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" PRIVATE "${BREEZEKIT_SOURCE_DIR}/source")
target_link_libraries(ai_service_rpc
    PUBLIC ai_entities ai_service_proto db_service_proto file_service_proto user_service_proto notify_service_proto
           ModelBridge::modelbridge_sdk chat2data_common BreezeDep::brpc
    PRIVATE file_entities gflags BreezeDep::leveldb OpenSSL::SSL OpenSSL::Crypto
            ZLIB::ZLIB Threads::Threads ${CMAKE_DL_LIBS})

add_executable(ai_service main.cpp aiServer.cpp
    "${BREEZEKIT_SOURCE_DIR}/source/BreezeEtcd.cpp"
    "${BREEZEKIT_SOURCE_DIR}/source/BreezeRPC.cpp"
    "${BREEZEKIT_SOURCE_DIR}/source/BreezeODB.cpp"
    "${BREEZEKIT_SOURCE_DIR}/source/BreezeRedis.cpp")
set_target_properties(ai_service PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(ai_service PRIVATE "${BREEZEKIT_SOURCE_DIR}/source")
target_link_libraries(ai_service PRIVATE ai_service_rpc gflags etcd-cpp-api Boost::boost)

if(BUILD_TESTING)
    find_package(GTest REQUIRED)
    add_executable(ai_service_test "${PROJECT_SOURCE_DIR}/tests/svc_aiService/aiService_test.cpp")
    set_target_properties(ai_service_test PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_definitions(ai_service_test PRIVATE AI_SCHEMA="${PROJECT_SOURCE_DIR}/data/sql/create_ai_tables.sql"
        AI_FILE_SCHEMA="${PROJECT_SOURCE_DIR}/data/sql/create_file_tables.sql")
    target_link_libraries(ai_service_test PRIVATE ai_service_rpc user_test_main)
    add_test(NAME ai_service_test COMMAND ai_service_test)
    set_tests_properties(ai_service_test PROPERTIES TIMEOUT 60)
endif()
