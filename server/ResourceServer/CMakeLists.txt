cmake_minimum_required(VERSION 3.16)
project(ResourceServer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 默认 Release（生产编译模式，优化 + 无调试信息）
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# 依赖通过 pkg-config 定位（Ubuntu apt 安装的库都带 .pc 文件）
find_package(PkgConfig REQUIRED)
find_package(spdlog REQUIRED)
pkg_check_modules(GRPCPP REQUIRED grpc++)
pkg_check_modules(PROTOBUF REQUIRED protobuf)
pkg_check_modules(JSONCPP REQUIRED jsoncpp)
pkg_check_modules(HIREDIS REQUIRED hiredis)

# ---- protobuf/gRPC 代码生成：用 Linux 的 protoc 重新生成，不依赖 Windows 产物 ----
set(PROTO_FILE ${CMAKE_CURRENT_SOURCE_DIR}/message.proto)
set(PROTO_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
file(MAKE_DIRECTORY ${PROTO_GEN_DIR})

add_custom_command(
    OUTPUT
        ${PROTO_GEN_DIR}/message.pb.cc
        ${PROTO_GEN_DIR}/message.grpc.pb.cc
    COMMAND protoc -I${CMAKE_CURRENT_SOURCE_DIR} --cpp_out=${PROTO_GEN_DIR} ${PROTO_FILE}
    COMMAND protoc -I${CMAKE_CURRENT_SOURCE_DIR} --grpc_out=${PROTO_GEN_DIR} --plugin=protoc-gen-grpc=/usr/bin/grpc_cpp_plugin ${PROTO_FILE}
    DEPENDS ${PROTO_FILE}
    COMMENT "Generating protobuf/gRPC code from message.proto"
    VERBATIM
)

set(PROTO_SOURCES
    ${PROTO_GEN_DIR}/message.pb.cc
    ${PROTO_GEN_DIR}/message.grpc.pb.cc
)

set(SERVER_SOURCES
    AsioIOServicePool.cpp
    base64.cpp
    UserMgr.cpp
    ResourceServer.cpp
    RedisMgr.cpp
    MysqlMgr.cpp
    MysqlDao.cpp
    MsgNode.cpp
    LogicWorker.cpp
    LogicSystem.cpp
    FileWorker.cpp
    FileSystem.cpp
    FileInfo.cpp
    DistLock.cpp
    ConfigMgr.cpp
    ChatServerGrpcClient.cpp
    CSession.cpp
    CServer.cpp
)

add_executable(ResourceServer ${SERVER_SOURCES} ${PROTO_SOURCES})

target_include_directories(ResourceServer PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../common
    ${PROTO_GEN_DIR}
    ${JSONCPP_INCLUDE_DIRS}
    ${HIREDIS_INCLUDE_DIRS}
    ${GRPCPP_INCLUDE_DIRS}
    ${PROTOBUF_INCLUDE_DIRS}
    /usr/local/mysql-connector-cpp/include
)

target_link_libraries(ResourceServer PRIVATE
    ${GRPCPP_LIBRARIES}
    ${PROTOBUF_LIBRARIES}
    ${JSONCPP_LIBRARIES}
    ${HIREDIS_LIBRARIES}
    /usr/local/mysql-connector-cpp/lib64/libmysqlcppconn8.so
    /usr/local/mysql-connector-cpp/lib64/libmysqlcppconn.so.9
    spdlog::spdlog
    boost_filesystem
    boost_system
    pthread
    dl
)
