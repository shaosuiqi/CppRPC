cmake_minimum_required(VERSION 3.20)
project(CppRPC LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)
find_package(Boost REQUIRED)
find_path(MUDUO_INCLUDE_DIR muduo/net/TcpServer.h REQUIRED)
find_library(MUDUO_NET_LIBRARY muduo_net REQUIRED)
find_library(MUDUO_BASE_LIBRARY muduo_base REQUIRED)
find_package(Protobuf 3.21 REQUIRED MODULE)
find_path(GLOG_INCLUDE_DIR glog/logging.h REQUIRED)
find_library(GLOG_LIBRARY glog REQUIRED)
find_path(ZOOKEEPER_INCLUDE_DIR zookeeper/zookeeper.h REQUIRED)
find_library(ZOOKEEPER_LIBRARY zookeeper_mt REQUIRED)

add_library(krpc_startup STATIC src/Krpcapplication.cc src/Krpcconfig.cc)
target_include_directories(krpc_startup PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/include")
target_include_directories(krpc_startup SYSTEM PUBLIC "${GLOG_INCLUDE_DIR}")
target_link_libraries(krpc_startup PUBLIC Threads::Threads "${GLOG_LIBRARY}")

add_library(krpc_socket STATIC src/KrpcSocket.cc)
target_include_directories(krpc_socket PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/include")

protobuf_generate_cpp(KRPC_PROTO_SRCS KRPC_PROTO_HDRS src/Krpcheader.proto)
add_library(krpc_protocol STATIC src/KrpcProtocol.cc ${KRPC_PROTO_SRCS} ${KRPC_PROTO_HDRS})
target_include_directories(krpc_protocol PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/include" "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(krpc_protocol PUBLIC protobuf::libprotobuf-lite)

add_library(krpc_discovery STATIC src/zookeeperutil.cc src/ZkServiceDiscovery.cc)
target_include_directories(krpc_discovery SYSTEM PUBLIC "${ZOOKEEPER_INCLUDE_DIR}")
target_compile_definitions(krpc_discovery PUBLIC THREADED)
target_link_libraries(krpc_discovery PUBLIC krpc_startup "${ZOOKEEPER_LIBRARY}" Threads::Threads)

add_library(krpc_channel STATIC src/Krpcchannel.cc src/KrpcChannelConfigured.cc)
target_link_libraries(krpc_channel PUBLIC protobuf::libprotobuf krpc_protocol krpc_socket krpc_startup krpc_discovery)

add_library(krpc_provider STATIC src/Krpcprovider.cc src/Krpccontroller.cc src/KrpcProviderMuduo.cc
            src/KrpcProviderWorkers.cc src/KrpcProviderRuntime.cc)
target_include_directories(krpc_provider SYSTEM PUBLIC "${MUDUO_INCLUDE_DIR}" ${Boost_INCLUDE_DIRS})
target_link_libraries(krpc_provider PUBLIC protobuf::libprotobuf krpc_protocol krpc_socket krpc_startup krpc_discovery
                      "${MUDUO_NET_LIBRARY}" "${MUDUO_BASE_LIBRARY}" Threads::Threads)

include(CTest)
if(BUILD_TESTING)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_executable(cpp20_toolchain_smoke tests/toolchain_smoke.cc)
    add_test(NAME cpp20_toolchain_smoke COMMAND cpp20_toolchain_smoke)

    add_executable(krpc_startup_tests tests/krpc_startup_test.cc)
    target_link_libraries(krpc_startup_tests PRIVATE krpc_startup)
    add_test(NAME krpc_startup COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tests/startup_test.py"
             $<TARGET_FILE:krpc_startup_tests>)
    set_tests_properties(krpc_startup PROPERTIES TIMEOUT 30)

    add_executable(krpc_socket_tests tests/krpc_socket_test.cc)
    target_link_libraries(krpc_socket_tests PRIVATE krpc_socket Threads::Threads)
    add_test(NAME krpc_socket COMMAND krpc_socket_tests)
    set_tests_properties(krpc_socket PROPERTIES TIMEOUT 20)

    add_executable(krpc_protocol_tests tests/krpc_protocol_test.cc)
    target_link_libraries(krpc_protocol_tests PRIVATE krpc_protocol)
    add_test(NAME krpc_protocol COMMAND krpc_protocol_tests)
    set_tests_properties(krpc_protocol PROPERTIES TIMEOUT 20)

    protobuf_generate_cpp(KRPC_CHANNEL_TEST_SRCS KRPC_CHANNEL_TEST_HDRS tests/channel_echo.proto)
    add_library(krpc_echo_proto STATIC ${KRPC_CHANNEL_TEST_SRCS} ${KRPC_CHANNEL_TEST_HDRS})
    target_include_directories(krpc_echo_proto PUBLIC "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(krpc_echo_proto PUBLIC protobuf::libprotobuf)

    add_executable(krpc_channel_tests tests/krpc_channel_test.cc)
    target_link_libraries(krpc_channel_tests PRIVATE krpc_channel krpc_echo_proto)
    add_test(NAME krpc_channel COMMAND krpc_channel_tests --configured)
    set_tests_properties(krpc_channel PROPERTIES TIMEOUT 20)

    add_executable(krpc_provider_tests tests/krpc_provider_test.cc)
    target_link_libraries(krpc_provider_tests PRIVATE krpc_provider krpc_channel krpc_echo_proto)
    add_test(NAME krpc_provider COMMAND krpc_provider_tests)
    set_tests_properties(krpc_provider PROPERTIES TIMEOUT 20)

    add_executable(krpc_reactor_tests tests/krpc_reactor_test.cc)
    target_link_libraries(krpc_reactor_tests PRIVATE krpc_provider krpc_channel krpc_echo_proto)
    add_test(NAME krpc_reactor COMMAND krpc_reactor_tests)
    set_tests_properties(krpc_reactor PROPERTIES TIMEOUT 30)

    add_executable(krpc_worker_tests tests/krpc_worker_test.cc)
    target_link_libraries(krpc_worker_tests PRIVATE krpc_provider krpc_channel krpc_echo_proto)
    add_test(NAME krpc_workers COMMAND krpc_worker_tests)
    set_tests_properties(krpc_workers PROPERTIES TIMEOUT 35)

    add_executable(krpc_zk_tests tests/krpc_zk_test.cc)
    target_link_libraries(krpc_zk_tests PRIVATE krpc_provider krpc_channel krpc_echo_proto)
    add_test(NAME krpc_registry COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tests/registry_test.py"
             $<TARGET_FILE:krpc_zk_tests>)
    set_tests_properties(krpc_registry PROPERTIES TIMEOUT 100)
endif()
