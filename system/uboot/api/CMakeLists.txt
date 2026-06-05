listenai_library_named(uboot_api)

set(UBOOT_API_PUBLIC_HEADERS "")
set(UBOOT_API_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../include)

set(UBOOT_RECOVERY_API_PATH OFF)
if(DEFINED CONFIG_BOOT_RECOVERY_API)
    set(UBOOT_RECOVERY_API_PATH ON)
    listenai_library_sources(
        uboot_recovery_api.c
        ../src/boot_flash.c
        ../src/boot_config.c
    )
endif()
list(APPEND UBOOT_API_PUBLIC_HEADERS
    ${UBOOT_API_INCLUDE_DIR}/uboot_recovery_api.h
)

# boot_info_store 二选一实现：app 端 components 会引用 boot_info_store_*；
# boot standalone build 由 uboot/src/CMakeLists.txt 自带，因此外层 SDK build
# 这里编入 uboot_api 库，跟 uboot_wdt_api 同款处理。
#
# 实现选择跟随 choice BOOT_INFO_STORE（OTA / Recovery 启用时默认 FLASH，
# 否则退到 AON）。详见 Kconfig.public 与 src/CMakeLists.txt 的对应分支。
if(NOT BOOT_STANDALONE_BUILD)
    if(DEFINED CONFIG_BOOT_INFO_STORE_FLASH)
        listenai_library_sources(../src/boot_info_store_flash.c)
    else()
        listenai_library_sources(../src/boot_info_store_aon.c)
    endif()
endif()
list(APPEND UBOOT_API_PUBLIC_HEADERS ${UBOOT_API_INCLUDE_DIR}/boot_info_store.h)

set(UBOOT_OTA_API_PATH OFF)
if(DEFINED CONFIG_BOOT_OTA_API OR DEFINED CONFIG_BOOT_OTA_PACKAGE)
    set(UBOOT_OTA_API_PATH ON)
    listenai_library_sources(
        uboot_ota_api.c
        ../src/boot_ota_lifecycle.c
        ../src/boot_ota_request.c
    )
endif()
list(APPEND UBOOT_API_PUBLIC_HEADERS ${UBOOT_API_INCLUDE_DIR}/uboot_ota_api.h)

# uboot_wdt_api 操作 IP_AP_WDT，是 app 端的 watchdog API。boot standalone
# build 阶段的 wdt 走 CP_WDT 寄存器，由 uboot/src/boot_watchdog.c 内的
# wrapper（uboot_wdt_feed -> boot_watchdog_feed）提供，所以这里仅在外层
# SDK build 中编入实现，避免 boot 自带 build 里出现两份同名符号。
# Header 始终暴露，作为 uboot api 表面的一部分。
if(NOT BOOT_STANDALONE_BUILD AND DEFINED CONFIG_BOOT_WDT_API)
    listenai_library_sources(
        uboot_wdt_api.c
    )
endif()
list(APPEND UBOOT_API_PUBLIC_HEADERS ${UBOOT_API_INCLUDE_DIR}/uboot_wdt_api.h)

set(UBOOT_POWER_API_PATH OFF)
if(DEFINED CONFIG_BOOT_POWER_API)
    set(UBOOT_POWER_API_PATH ON)
    listenai_library_sources(
        uboot_power_api.c
    )
endif()
list(APPEND UBOOT_API_PUBLIC_HEADERS ${UBOOT_API_INCLUDE_DIR}/uboot_power_api.h)

set(UBOOT_FEATURES_API_PATH OFF)
if(DEFINED CONFIG_BOOT_FEATURES_API)
    set(UBOOT_FEATURES_API_PATH ON)
    listenai_library_sources(
        uboot_features_api.c
    )
endif()
list(APPEND UBOOT_API_PUBLIC_HEADERS
    ${UBOOT_API_INCLUDE_DIR}/uboot_features_api.h
    ${UBOOT_API_INCLUDE_DIR}/uboot_features.h
)

if(DEFINED CONFIG_BOOT_OTA_API
   OR DEFINED CONFIG_BOOT_OTA_PACKAGE
   OR DEFINED CONFIG_BOOT_RECOVERY_API)
    listenai_library_sources(
        boot_control_store_lisa_flash.c
    )
endif()

if(UBOOT_RECOVERY_API_PATH OR UBOOT_OTA_API_PATH)
    listenai_library_sources(
        ../src/boot_ota_handoff.c
    )
endif()

listenai_include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
)

target_include_directories(${LISTENAI_CURRENT_LIBRARY} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

install(TARGETS uboot_api ARCHIVE DESTINATION lib)
if(UBOOT_API_PUBLIC_HEADERS)
    install(FILES ${UBOOT_API_PUBLIC_HEADERS} DESTINATION include)
endif()

set(UBOOT_API_DIST_DIR ${CMAKE_BINARY_DIR}/dist/uboot_api)
add_custom_command(TARGET uboot_api POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory
            ${UBOOT_API_DIST_DIR}/lib ${UBOOT_API_DIST_DIR}/include
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:uboot_api> ${UBOOT_API_DIST_DIR}/lib/
    VERBATIM
)
if(UBOOT_API_PUBLIC_HEADERS)
    add_custom_command(TARGET uboot_api POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${UBOOT_API_PUBLIC_HEADERS} ${UBOOT_API_DIST_DIR}/include/
        VERBATIM
    )
endif()
