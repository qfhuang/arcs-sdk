# set(PLAYER_SRC ON)
option(LISA_PLAYER_DECODE_LOG_AUDIO_CACHE
    "Enable lisa_player decode audio cache logging"
    OFF)

if (DEFINED CONFIG_SDK_MODULE_LISA_PLAYER)
    if (NOT DEFINED PLAYER_SRC)
        listenai_link_libraries(m)
        listenai_link_libraries(${CMAKE_CURRENT_SOURCE_DIR}/liblisa_player.a)
        listenai_link_libraries(${CMAKE_CURRENT_SOURCE_DIR}/libplatform_track.a)
    else()
        # 如果定义了 PLAYER_SRC，则编译源码，并在构建完成后更新当前目录的预编译库
        add_subdirectory(lisa_player)
        if (CONFIG_SDK_MODULE_LISA_PLAYER_DECODE_LOG_AUDIO_CACHE OR LISA_PLAYER_DECODE_LOG_AUDIO_CACHE)
            target_compile_definitions(lisa_player PRIVATE LISA_PLAYER_DECODE_LOG_AUDIO_CACHE)
        endif()
        add_custom_target(lisa_player_copy_libraries ALL
            COMMAND ${CMAKE_COMMAND} -E copy
                "$<TARGET_FILE:lisa_player>"
                "${CMAKE_CURRENT_SOURCE_DIR}/liblisa_player.a"
            COMMAND ${CMAKE_COMMAND} -E copy
                "$<TARGET_FILE:platform_track>"
                "${CMAKE_CURRENT_SOURCE_DIR}/libplatform_track.a"
            COMMENT "Copy lisa_player libraries back to ${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
        add_dependencies(lisa_player_copy_libraries lisa_player platform_track)
    endif()
    listenai_include_directories(./)
endif()
