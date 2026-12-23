find_package(GTest CONFIG QUIET)

if(NOT GTest_FOUND)
  include(FetchContent)
  FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
    URL_HASH SHA256=7b42b4d6ed48810c5362c265a17faebe90dc2373c885e5216439d37927f02926
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
endif()

add_library(communication_test_support INTERFACE)
target_include_directories(communication_test_support INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(communication_test_support INTERFACE communication_domain GTest::gmock)

add_executable(communication_unit_tests
  unit/TextTest.cpp
  unit/ValueTypeTest.cpp
  unit/MessageBodyTest.cpp
  unit/ConversationTest.cpp
  unit/OpenConversationTest.cpp
  unit/SendMessageTest.cpp
  unit/MarkConversationReadTest.cpp
  unit/ListMessagesTest.cpp
  unit/ListConversationsTest.cpp
  unit/MqttTopicsTest.cpp
  unit/UuidIdentifierSourceTest.cpp
  unit/CallDomainTest.cpp
  unit/ManageCallTest.cpp)
target_link_libraries(communication_unit_tests PRIVATE
  communication_app communication_test_support GTest::gtest GTest::gmock GTest::gtest_main)

include(GoogleTest)
gtest_discover_tests(communication_unit_tests)

if(COMMUNICATION_BUILD_ADAPTERS)
  add_executable(communication_adapter_tests
    adapters/JwksPrincipalAuthenticatorTest.cpp
    adapters/MqttCommandDispatcherTest.cpp
    adapters/ChatWireAndSettingsTest.cpp
    adapters/VoiceCallingAdaptersTest.cpp)
  target_link_libraries(communication_adapter_tests PRIVATE
    communication_adapters communication_test_support communication_warnings
    GTest::gtest GTest::gmock GTest::gtest_main)
  gtest_discover_tests(communication_adapter_tests)

  add_executable(communication_persistence_integration_tests
    integration/PersistenceAndCacheIntegrationTest.cpp)
  target_link_libraries(communication_persistence_integration_tests PRIVATE
    communication_adapters communication_warnings GTest::gtest)

  add_executable(communication_integration_tests
    integration/CommunicationIntegrationTest.cpp)
  target_link_libraries(communication_integration_tests PRIVATE
    communication_adapters communication_warnings GTest::gtest)
endif()
