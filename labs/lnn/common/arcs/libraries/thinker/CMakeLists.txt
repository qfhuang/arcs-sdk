set(THINKER_LIB_NAME libthinker.a)

if(CONFIG_THINKER_LIB_LOG)
    set(THINKER_LIB_NAME libthinker_log.a)
endif()

set(THINKER_LIB_PATH ${CMAKE_CURRENT_SOURCE_DIR}/${THINKER_LIB_NAME})

if(NOT EXISTS ${THINKER_LIB_PATH})
    message(FATAL_ERROR "Thinker library not found: ${THINKER_LIB_PATH}")
endif()

message(STATUS "Thinker library: ${THINKER_LIB_NAME}")

add_library(thinker INTERFACE)

target_include_directories(thinker INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(thinker INTERFACE
    -Wl,--start-group
    ${THINKER_LIB_PATH}
    lunna
    m
    -Wl,--end-group
)
