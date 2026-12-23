foreach(_cfg IN ITEMS DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
  if(DEFINED CMAKE_MAP_IMPORTED_CONFIG_${_cfg}
     AND NOT "None" IN_LIST CMAKE_MAP_IMPORTED_CONFIG_${_cfg}
     AND NOT "NONE" IN_LIST CMAKE_MAP_IMPORTED_CONFIG_${_cfg})
    set(CMAKE_MAP_IMPORTED_CONFIG_${_cfg} "${CMAKE_MAP_IMPORTED_CONFIG_${_cfg}};None" CACHE STRING "" FORCE)
  endif()
endforeach()

find_package(Qt6 REQUIRED COMPONENTS Core Sql)
find_package(Drogon REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Boost REQUIRED)

find_package(Protobuf CONFIG QUIET)
if(NOT Protobuf_FOUND)
  find_package(Protobuf REQUIRED)
endif()

if(TARGET protobuf::protoc)
  set(COMMUNICATION_PROTOC $<TARGET_FILE:protobuf::protoc>)
else()
  find_program(COMMUNICATION_PROTOC NAMES protoc REQUIRED)
endif()

find_package(c-ares CONFIG QUIET)
find_package(gRPC CONFIG QUIET)
if(TARGET gRPC::grpc++)
  set(COMMUNICATION_GRPC_LIB gRPC::grpc++)
  set(COMMUNICATION_GRPC_PLUGIN $<TARGET_FILE:gRPC::grpc_cpp_plugin>)
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(GRPC REQUIRED IMPORTED_TARGET grpc++)
  set(COMMUNICATION_GRPC_LIB PkgConfig::GRPC)
  find_program(COMMUNICATION_GRPC_PLUGIN NAMES grpc_cpp_plugin REQUIRED)
endif()

include(FetchContent)

set(TINYORM_TAG v0.38.1)
set(TINYORM_COMMIT 2827c6bd24d2eb622e39a8654bace4a7e35921c0)

set(TOM OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_DRIVERS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(TinyOrm
  GIT_REPOSITORY https://github.com/silverqx/TinyORM.git
  GIT_TAG ${TINYORM_COMMIT}
  GIT_SHALLOW FALSE)
FetchContent_MakeAvailable(TinyOrm)

set(CONTRACTS_DIR ${CMAKE_SOURCE_DIR}/.contracts/spoken CACHE PATH
    "Where the synced .proto files live")
set(GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/contracts)

if(NOT EXISTS ${CONTRACTS_DIR}/identity/v1/identity.proto
   OR NOT EXISTS ${CONTRACTS_DIR}/order/v1/order.proto
   OR NOT EXISTS ${CONTRACTS_DIR}/fleet/v1/fleet.proto
   OR NOT EXISTS ${CONTRACTS_DIR}/notification/v1/notification.proto
   OR NOT EXISTS ${CONTRACTS_DIR}/communication/v1/call.proto
   OR NOT EXISTS ${CONTRACTS_DIR}/communication/v1/chat.proto)
  message(FATAL_ERROR
    "${CONTRACTS_DIR} is missing required .proto files. "
    "Run bin/sync-contracts or pass -DCONTRACTS_DIR=... before configuring.")
endif()

set(GRPC_PROTO_FILES
  ${CONTRACTS_DIR}/common/v1/common.proto
  ${CONTRACTS_DIR}/identity/v1/identity.proto
  ${CONTRACTS_DIR}/order/v1/order.proto
  ${CONTRACTS_DIR}/fleet/v1/fleet.proto
  ${CONTRACTS_DIR}/notification/v1/notification.proto)

set(CHAT_PROTO_FILES
  ${CONTRACTS_DIR}/communication/v1/call.proto
  ${CONTRACTS_DIR}/communication/v1/chat.proto)

set(GENERATED_SOURCES
  ${GENERATED_DIR}/common/v1/common.pb.cc
  ${GENERATED_DIR}/identity/v1/identity.pb.cc
  ${GENERATED_DIR}/identity/v1/identity.grpc.pb.cc
  ${GENERATED_DIR}/order/v1/order.pb.cc
  ${GENERATED_DIR}/order/v1/order.grpc.pb.cc
  ${GENERATED_DIR}/fleet/v1/fleet.pb.cc
  ${GENERATED_DIR}/fleet/v1/fleet.grpc.pb.cc
  ${GENERATED_DIR}/notification/v1/notification.pb.cc
  ${GENERATED_DIR}/notification/v1/notification.grpc.pb.cc
  ${GENERATED_DIR}/communication/v1/call.pb.cc
  ${GENERATED_DIR}/communication/v1/chat.pb.cc)

set(GENERATED_HEADERS
  ${GENERATED_DIR}/common/v1/common.pb.h
  ${GENERATED_DIR}/identity/v1/identity.pb.h
  ${GENERATED_DIR}/identity/v1/identity.grpc.pb.h
  ${GENERATED_DIR}/order/v1/order.pb.h
  ${GENERATED_DIR}/order/v1/order.grpc.pb.h
  ${GENERATED_DIR}/fleet/v1/fleet.pb.h
  ${GENERATED_DIR}/fleet/v1/fleet.grpc.pb.h
  ${GENERATED_DIR}/notification/v1/notification.pb.h
  ${GENERATED_DIR}/notification/v1/notification.grpc.pb.h
  ${GENERATED_DIR}/communication/v1/call.pb.h
  ${GENERATED_DIR}/communication/v1/chat.pb.h)

file(MAKE_DIRECTORY ${GENERATED_DIR})

add_custom_command(
  OUTPUT ${GENERATED_SOURCES} ${GENERATED_HEADERS}
  COMMAND ${COMMUNICATION_PROTOC}
    --proto_path=${CONTRACTS_DIR}
    --cpp_out=${GENERATED_DIR}
    --grpc_out=${GENERATED_DIR}
    --plugin=protoc-gen-grpc=${COMMUNICATION_GRPC_PLUGIN}
    ${GRPC_PROTO_FILES}
  COMMAND ${COMMUNICATION_PROTOC}
    --proto_path=${CONTRACTS_DIR}
    --cpp_out=${GENERATED_DIR}
    ${CHAT_PROTO_FILES}
  DEPENDS ${GRPC_PROTO_FILES} ${CHAT_PROTO_FILES}
  COMMENT "Generating C++ stubs from the pinned contract"
  VERBATIM)

add_library(communication_contracts STATIC ${GENERATED_SOURCES})
target_include_directories(communication_contracts PUBLIC ${GENERATED_DIR})
target_link_libraries(communication_contracts PUBLIC ${COMMUNICATION_GRPC_LIB} protobuf::libprotobuf)
target_compile_options(communication_contracts PRIVATE -w)

set(MQTT_CPP_TAG v13.2.3)
set(MQTT_CPP_COMMIT 282b0aac345793f785cfc37abced6ec019cebe1c)

FetchContent_Declare(mqtt_cpp
  GIT_REPOSITORY https://github.com/redboltz/mqtt_cpp.git
  GIT_TAG ${MQTT_CPP_COMMIT}
  GIT_SHALLOW FALSE
  SOURCE_SUBDIR headers-only-do-not-configure)
FetchContent_MakeAvailable(mqtt_cpp)

add_library(communication_mqtt_cpp INTERFACE)
target_include_directories(communication_mqtt_cpp SYSTEM INTERFACE ${mqtt_cpp_SOURCE_DIR}/include)
target_link_libraries(communication_mqtt_cpp INTERFACE Boost::boost OpenSSL::SSL OpenSSL::Crypto)
target_compile_definitions(communication_mqtt_cpp INTERFACE
  MQTT_USE_TLS
  MQTT_STD_VARIANT
  MQTT_STD_OPTIONAL
  MQTT_STD_STRING_VIEW)

add_library(communication_adapters STATIC
  auth/JwksPrincipalAuthenticator.cpp
  cache/RedisPresenceAndUnreadStore.cpp
  grpc/GrpcCallWakeupNotifier.cpp
  grpc/GrpcOrderCallAuthorizer.cpp
  grpc/GrpcPrincipalDirectory.cpp
  http/CommunicationController.cpp
  http/HealthController.cpp
  http/RequestWorkers.cpp
  ice/CloudflareTurnIceProvider.cpp
  ice/CoturnHmacIceProvider.cpp
  mqtt/MqttCommandDispatcher.cpp
  mqtt/MqttMessageBroadcaster.cpp
  mqtt/MqttOutboxConsumer.cpp
  observability/Metrics.cpp
  persistence/DatabasePool.cpp
  persistence/PostgresCallRepository.cpp
  persistence/PostgresConversationRepository.cpp
  persistence/PostgresMessageRepository.cpp
  persistence/PostgresReadStateRepository.cpp
  persistence/Sql.cpp
  persistence/SqlMigrator.cpp
  system/Settings.cpp
  wire/ChatWire.cpp)

target_link_libraries(communication_adapters
  PUBLIC
    communication_app
    communication_contracts
    communication_mqtt_cpp
    Drogon::Drogon
    TinyOrm::TinyOrm
    Qt6::Core
    Qt6::Sql
    OpenSSL::SSL
    OpenSSL::Crypto
  PRIVATE communication_warnings)

add_executable(kinetix-communication-service ${CMAKE_SOURCE_DIR}/src/main.cpp)
target_link_libraries(kinetix-communication-service PRIVATE communication_adapters communication_warnings)
