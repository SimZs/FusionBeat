cmake_minimum_required(VERSION 3.16)

# All pinned managed components are kept in the repository workspace.  This
# fallback lets an explicitly offline build skip the registry check while using
# the exact same component sources recorded in dependencies.lock.
if("$ENV{IDF_COMPONENT_MANAGER}" STREQUAL "0")
    file(GLOB FUSIONBEAT_MANAGED_COMPONENTS
         "${CMAKE_CURRENT_LIST_DIR}/managed_components/*")
    list(APPEND EXTRA_COMPONENT_DIRS ${FUSIONBEAT_MANAGED_COMPONENTS})
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(FusionBeat VERSION 0.1.0)

# ESP-TLS 5.5 opens only the first address returned by lwIP. Let the radio
# worker retain the other addresses for this HTTP connection attempt.
idf_component_get_property(tls_component esp-tls COMPONENT_LIB)
target_compile_definitions(${tls_component} PRIVATE lwip_getaddrinfo=fusionbeat_tls_getaddrinfo)

