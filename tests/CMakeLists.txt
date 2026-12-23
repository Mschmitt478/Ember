# Copyright (c) 2014 - 2026 Ember
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

set(EXECUTABLE_NAME unit_tests)

set(EXECUTABLE_SRC
    SRP6.cpp
    DynamicBuffer.cpp
    IntrusiveStorage.cpp
    BinaryStreamPMR.cpp
    GruntProtocol.cpp
    Patcher.cpp
    IPBan.cpp
    DNS.cpp
    PINAuthenticator.cpp
    UTF8Utilities.cpp
    STUN.cpp
    FNV1.cpp
    Ports.cpp
    GameIntegrity.cpp
    IntegrityData.cpp
    PatchGraph.cpp
    MPQ.cpp
    BinaryStream.cpp
    BufferAdaptor.cpp
    ThreadUtility.cpp
    BufferAdaptorPMR.cpp
    BufferUtility.cpp
    TLSBlockAllocator.cpp
    StaticBuffer.cpp
    GameVersion.cpp
    FileBuffer.cpp
    NullBuffer.cpp
    Utilities.cpp
    Commands.cpp
    ClientIdent.cpp
    PacketCrypto.cpp
    Protogen.cpp
    PackedGuid.cpp
    CommandHistory.cpp
)

if(WIN32)
    set(EXECUTABLE_SRC ${EXECUTABLE_SRC} resources.rc)
endif()

add_executable(${EXECUTABLE_NAME}
    ${EXECUTABLE_SRC}
    $<TARGET_OBJECTS:liblogin>
    $<TARGET_OBJECTS:libmdns>
)

target_include_directories(${EXECUTABLE_NAME} PUBLIC ../src ../src/tools)
target_link_libraries(${EXECUTABLE_NAME} PRIVATE gtest gtest_main libprotogen liblogin libmdns protocol ports shared allocators spark srp6 libmdns stun mpq ${BOTAN_TARGET} Boost::container Boost::program_options)
gtest_discover_tests(${EXECUTABLE_NAME})

add_executable(world_ownership_probe ${CMAKE_SOURCE_DIR}/scripts/lab/world_ownership_probe.cpp)
target_include_directories(world_ownership_probe PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME WorldPlayerOwnership COMMAND world_ownership_probe)
install(TARGETS world_ownership_probe RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/tools)
add_executable(world_handoff_probe ${CMAKE_SOURCE_DIR}/scripts/lab/world_handoff_probe.cpp)
target_include_directories(world_handoff_probe PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(world_handoff_probe PRIVATE Threads::Threads)
add_test(NAME WorldPlayerHandoff COMMAND world_handoff_probe)
set_tests_properties(WorldPlayerHandoff PROPERTIES TIMEOUT 15)
install(TARGETS world_handoff_probe RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/tools)
add_executable(world_movement_probe ${CMAKE_SOURCE_DIR}/scripts/lab/world_movement_probe.cpp)
target_include_directories(world_movement_probe PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(world_movement_probe PRIVATE Threads::Threads)
add_test(NAME WorldPlayerMovement COMMAND world_movement_probe)
set_tests_properties(WorldPlayerMovement PROPERTIES TIMEOUT 15)
install(TARGETS world_movement_probe RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/tools)
add_executable(player_spawn_probe ${CMAKE_SOURCE_DIR}/scripts/lab/player_spawn_probe.cpp)
target_include_directories(player_spawn_probe PRIVATE ${CMAKE_SOURCE_DIR}/src/libs/protocol/include)
add_test(NAME PlayerSpawnPackets COMMAND player_spawn_probe)
set_tests_properties(PlayerSpawnPackets PROPERTIES TIMEOUT 15)
install(TARGETS player_spawn_probe RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/tools)
add_executable(local_world_bridge_probe ${CMAKE_SOURCE_DIR}/scripts/lab/local_world_bridge_probe.cpp)
target_include_directories(local_world_bridge_probe PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/src/libs/shared)
target_link_libraries(local_world_bridge_probe PRIVATE Threads::Threads)
add_test(NAME LocalWorldBridge COMMAND local_world_bridge_probe)
set_tests_properties(LocalWorldBridge PROPERTIES TIMEOUT 15)
install(TARGETS local_world_bridge_probe RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/tools)

add_executable(world_session_probe ${CMAKE_SOURCE_DIR}/scripts/lab/world_session_probe.cpp)
target_include_directories(world_session_probe PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(world_session_probe PRIVATE Threads::Threads)
add_test(NAME WorldPlayerSession COMMAND world_session_probe)
set_tests_properties(WorldPlayerSession PROPERTIES TIMEOUT 15)
install(TARGETS world_session_probe RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/tools)

add_executable(local_player_entry_probe ${CMAKE_SOURCE_DIR}/scripts/lab/local_player_entry_probe.cpp)
target_include_directories(local_player_entry_probe PRIVATE ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/src/libs/shared ${CMAKE_SOURCE_DIR}/src/libs/protocol/include)
target_link_libraries(local_player_entry_probe PRIVATE Threads::Threads)
add_test(NAME LocalPlayerEntry COMMAND local_player_entry_probe)
set_tests_properties(LocalPlayerEntry PROPERTIES TIMEOUT 15)
install(TARGETS local_player_entry_probe RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/tools)

add_executable(startup_gate_probe ${CMAKE_SOURCE_DIR}/scripts/lab/startup_gate_probe.cpp)
target_include_directories(startup_gate_probe PRIVATE ${CMAKE_SOURCE_DIR}/src/libs/core/service/include)
target_link_libraries(startup_gate_probe PRIVATE Threads::Threads)
add_test(NAME ServiceStartupGate COMMAND startup_gate_probe)
set_tests_properties(ServiceStartupGate PROPERTIES TIMEOUT 15)
install(TARGETS startup_gate_probe RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/tools)

add_custom_command(TARGET ${EXECUTABLE_NAME} PRE_BUILD
                   COMMAND ${CMAKE_COMMAND} -E copy_directory
                   ${CMAKE_SOURCE_DIR}/tests/test_data ${CMAKE_CURRENT_BINARY_DIR}/test_data)

file(GLOB PROTOGEN_TEMPLATE_SRCS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/tools/protogen/templates/*.h_)

set(PROTOGEN_TEMPLATE_COPIES)

foreach(src IN LISTS PROTOGEN_TEMPLATE_SRCS)
    get_filename_component(name ${src} NAME)
    set(dst ${CMAKE_CURRENT_BINARY_DIR}/test_data/templates/${name})
    add_custom_command(
        OUTPUT ${dst}
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${src} ${dst}
        DEPENDS ${src}
        COMMENT "Copying protogen template ${name}"
    )
    list(APPEND PROTOGEN_TEMPLATE_COPIES ${dst})
endforeach()

set(target_name copy_protogen_test_templates)
add_custom_target(copy_protogen_test_templates DEPENDS ${PROTOGEN_TEMPLATE_COPIES})

# not really a code gen target but since it's related, it'll do
set_target_properties(${target_name} PROPERTIES FOLDER "Code Generation")
add_dependencies(${EXECUTABLE_NAME} copy_protogen_test_templates)

install(TARGETS ${EXECUTABLE_NAME} RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX})
install(DIRECTORY test_data/ DESTINATION ${CMAKE_INSTALL_PREFIX}/test_data)
add_executable(world_entity_probe ${CMAKE_SOURCE_DIR}/scripts/lab/world_entity_probe.cpp)
target_include_directories(world_entity_probe PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(world_entity_probe PRIVATE Threads::Threads)
add_test(NAME WorldEntityObservation COMMAND world_entity_probe)
install(TARGETS world_entity_probe RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/tools)

add_executable(scenario_seed_probe ${CMAKE_SOURCE_DIR}/scripts/lab/scenario_seed_probe.cpp)
target_include_directories(scenario_seed_probe PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME WorldScenarioSeed COMMAND scenario_seed_probe)
install(TARGETS scenario_seed_probe RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/tools)
