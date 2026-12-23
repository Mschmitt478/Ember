# Copyright (c) 2014 - 2026 Ember
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

add_subdirectory(dbcparser)
add_subdirectory(dbutils)
add_subdirectory(rpcgen)
add_subdirectory(protogen)

if(BUILD_OPT_TOOLS)
    add_subdirectory(packetconvert)
    add_subdirectory(srpgen)
    add_subdirectory(stun)
    add_subdirectory(portopen)
	add_subdirectory(mpqextract)
	add_subdirectory(blaze)
endif()

# Internal functional probe built with the Linux lab image, not a game client.
if(UNIX AND BUILD_OPT_TOOLS)
    add_executable(ember-lab-character-list
        ${CMAKE_SOURCE_DIR}/scripts/lab/character_list_probe.cpp
        ${CMAKE_SOURCE_DIR}/src/world/MapRunner.cpp
        ${CMAKE_SOURCE_DIR}/src/world/Watchdog.cpp
    )
    add_dependencies(ember-lab-character-list FB_SCHEMA_COMPILE SPARK_RPC_GENERATE)
    target_include_directories(ember-lab-character-list PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(ember-lab-character-list PRIVATE protocol spark logger asio_impl shared thread Threads::Threads)
    install(TARGETS ember-lab-character-list RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/tools)
    add_executable(ember-lab-local-world ${CMAKE_SOURCE_DIR}/scripts/lab/local_world_service_probe.cpp)
    target_include_directories(ember-lab-local-world PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(ember-lab-local-world PRIVATE libworld asio_impl logger commands Boost::program_options Threads::Threads)
    install(TARGETS ember-lab-local-world RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/tools)
endif()
