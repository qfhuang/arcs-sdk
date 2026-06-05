set(_BOOT_ARCS_BASE "${ARCS_SDK_BASE}")
if(NOT _BOOT_ARCS_BASE)
    set(_BOOT_ARCS_BASE "$ENV{ARCS_BASE}")
endif()

if(NOT _BOOT_ARCS_BASE)
    message(FATAL_ERROR "ARCS_SDK_BASE or ARCS_BASE must be set")
endif()

get_filename_component(_BOOT_STANDALONE_HELPER_DIR "${CMAKE_CURRENT_LIST_DIR}" ABSOLUTE)
get_filename_component(_BOOT_STANDALONE_DEFAULT_ROOT "${_BOOT_STANDALONE_HELPER_DIR}/.." ABSOLUTE)

if(NOT DEFINED BOOT_STANDALONE_UBOOT_ROOT)
    set(BOOT_STANDALONE_UBOOT_ROOT "${_BOOT_STANDALONE_DEFAULT_ROOT}")
endif()

if(NOT DEFINED BOOT_STANDALONE_PROJECT_NAME)
    set(BOOT_STANDALONE_PROJECT_NAME boot)
endif()

if(NOT DEFINED BOOT_STANDALONE_CONFIG_DEFAULT)
    set(BOOT_STANDALONE_CONFIG_DEFAULT "${BOOT_STANDALONE_UBOOT_ROOT}/prj.conf")
endif()

if(NOT DEFINED CONFIG_DEFAULT)
    set(CONFIG_DEFAULT "${BOOT_STANDALONE_CONFIG_DEFAULT}")
endif()

if(DEFINED BOOT_STANDALONE_CONFIG_FINGERPRINT)
    # The outer boot-only wrapper bumps this value when config content changes.
    set(_BOOT_STANDALONE_CONFIG_FINGERPRINT "${BOOT_STANDALONE_CONFIG_FINGERPRINT}")
endif()

function(_boot_standalone_resolve_config_path out_var config_path)
    if(IS_ABSOLUTE "${config_path}")
        set(${out_var} "${config_path}" PARENT_SCOPE)
    else()
        set(${out_var} "${CMAKE_CURRENT_SOURCE_DIR}/${config_path}" PARENT_SCOPE)
    endif()
endfunction()

function(_boot_standalone_bool_from_configs out_var symbol)
    set(_boot_value OFF)

    foreach(_boot_config IN LISTS ARGN)
        if(NOT EXISTS "${_boot_config}")
            continue()
        endif()

        file(
            STRINGS "${_boot_config}" _boot_matches
            REGEX "^(CONFIG_${symbol}=y|# CONFIG_${symbol} is not set)$"
        )

        foreach(_boot_line IN LISTS _boot_matches)
            if(_boot_line STREQUAL "CONFIG_${symbol}=y")
                set(_boot_value ON)
            else()
                set(_boot_value OFF)
            endif()
        endforeach()
    endforeach()

    set(${out_var} "${_boot_value}" PARENT_SCOPE)
endfunction()

function(_boot_standalone_config_has_assignment_in_configs out_var symbol)
    set(_boot_found OFF)

    foreach(_boot_config IN LISTS ARGN)
        if(NOT EXISTS "${_boot_config}")
            continue()
        endif()

        file(
            STRINGS "${_boot_config}" _boot_matches
            REGEX "^(CONFIG_${symbol}=|# CONFIG_${symbol} is not set)$"
        )

        if(_boot_matches)
            set(_boot_found ON)
            break()
        endif()
    endforeach()

    set(${out_var} "${_boot_found}" PARENT_SCOPE)
endfunction()

function(_boot_standalone_config_has_assignment out_var symbol config_path)
    set(_boot_found OFF)

    if(EXISTS "${config_path}")
        file(STRINGS "${config_path}" _boot_matches REGEX "^CONFIG_${symbol}=")
        if(_boot_matches)
            set(_boot_found ON)
        endif()
    endif()

    set(${out_var} "${_boot_found}" PARENT_SCOPE)
endfunction()

function(_boot_standalone_relocate_files location)
    foreach(_boot_file ${ARGN})
        listenai_code_relocate(FILES ${_boot_file} LOCATION ${location})
    endforeach()
endfunction()

_boot_standalone_resolve_config_path(_boot_config_default_path "${CONFIG_DEFAULT}")
set(_BOOT_STANDALONE_CONFIG_SCAN_FILES "${_boot_config_default_path}")
if(DEFINED CONFIG_FILES)
    foreach(_boot_config_file IN LISTS CONFIG_FILES)
        _boot_standalone_resolve_config_path(_boot_config_file_path "${_boot_config_file}")
        list(APPEND _BOOT_STANDALONE_CONFIG_SCAN_FILES "${_boot_config_file_path}")
    endforeach()
endif()

_boot_standalone_bool_from_configs(
    _BOOT_STANDALONE_ENABLE_BOOT_SECOND_STAGE
    BOOT_SECOND_STAGE
    ${_BOOT_STANDALONE_CONFIG_SCAN_FILES}
)
_boot_standalone_bool_from_configs(
    _BOOT_STANDALONE_ENABLE_BOOT_ADB
    BOOT_ADB
    ${_BOOT_STANDALONE_CONFIG_SCAN_FILES}
)
_boot_standalone_bool_from_configs(
    _BOOT_STANDALONE_ENABLE_BOOT_ADB_SYNC
    BOOT_ADB_SYNC
    ${_BOOT_STANDALONE_CONFIG_SCAN_FILES}
)
_boot_standalone_bool_from_configs(
    _BOOT_STANDALONE_ENABLE_BOOT_ADB_BACKEND_CHERRYUSB
    BOOT_ADB_BACKEND_CHERRYUSB
    ${_BOOT_STANDALONE_CONFIG_SCAN_FILES}
)
if(NOT DEFINED BOARD)
    set(BOARD arcs_evb CACHE STRING "Target board")
endif()

# Boot 跑在 AP 核 (hartid=0)。BOARD -> SoC 分发：
#   arcs_* / lisa_* -> arcs
#   venusa_*        -> venusa
if(BOARD MATCHES "^venusa")
    set(_BOOT_STANDALONE_SOC venusa)
else()
    set(_BOOT_STANDALONE_SOC arcs)
endif()

set(_BOOT_STANDALONE_REQUIRED_CONFIGS "")
list(APPEND _BOOT_STANDALONE_REQUIRED_CONFIGS
    "# CONFIG_LINK_OPTION_LISTENAI_LIBRARY_WHOLE_ARCHIVE is not set"
    "CONFIG_LINK_OPTION_LISTENAI_LIBRARY_GROUP=y"
)

# Boot 自身的 Kconfig 树不引入板级 Kconfig（避免 SoC 默认值冲掉 boot link
# script 期望的内存布局），但仍然需要让 Kconfig.public 里 select if
# BOARD_<X> 之类的判定可见当前板。把 CMake BOARD 提升成对应的 CONFIG
# 符号注入即可，不依赖 BOARD_KCONFIG_PATH。
string(TOUPPER "${BOARD}" _BOOT_STANDALONE_BOARD_UPPER)
list(APPEND _BOOT_STANDALONE_REQUIRED_CONFIGS
    "CONFIG_BOARD_${_BOOT_STANDALONE_BOARD_UPPER}=y"
)

# VenusA boot 跑 AP (BOOT_HARTID=0, 跟 arcs boot 一致)。csk7002g6u/Kconfig
# .defconfig 默认 HARTID=1 是 SDK app 用的 (helloworld 默认跑 CP)。
# boot 必须 override 到 0, 让 .config 内 CONFIG_HARTID 跟编译 macro
# BOOT_HARTID 一致, 否则 venusa hal 内某些 #ifdef CONFIG_HARTID 走 CP
# 路径让 AP boot 跑挂。实证: helloworld_ap.conf 内 CONFIG_HARTID=0 override
# 后跑通 AP, 输出 "Running on cpu-id: 0 + Hello, world!"。
if(_BOOT_STANDALONE_SOC STREQUAL "venusa")
    list(APPEND _BOOT_STANDALONE_REQUIRED_CONFIGS
        "CONFIG_HARTID=0"
    )
endif()

if(_BOOT_STANDALONE_ENABLE_BOOT_ADB OR _BOOT_STANDALONE_ENABLE_BOOT_ADB_SYNC)
    if(_BOOT_STANDALONE_ENABLE_BOOT_ADB_BACKEND_CHERRYUSB)
        list(APPEND _BOOT_STANDALONE_REQUIRED_CONFIGS
            "CONFIG_CHERRYUSB=y"
            "CONFIG_CHERRYUSB_DEVICE=y"
            "CONFIG_CHERRYUSB_DEVICE_MUSB_LISA=y"
            "CONFIG_CHERRYUSB_APP_CLASS=y"
            "CONFIG_ADB=y"
        )
    else()
        list(APPEND _BOOT_STANDALONE_REQUIRED_CONFIGS
            "CONFIG_TINY_USB=y"
            "CONFIG_TINY_USB_USE_CUSTOM_CONFIG_FILE=y"
            "CONFIG_TINY_USB_CONFIG_FILE=\"boot_tusb_config.h\""
            "CONFIG_TUSB_APP_CLASS=y"
            "CONFIG_ADB=y"
        )
    endif()
endif()

if(_BOOT_STANDALONE_ENABLE_BOOT_ADB OR _BOOT_STANDALONE_ENABLE_BOOT_ADB_SYNC)
    if(_BOOT_STANDALONE_ENABLE_BOOT_ADB_BACKEND_CHERRYUSB)
        set(_BOOT_STANDALONE_BOOT_ADB_HEAP_SIZE "0x42000")
    else()
        set(_BOOT_STANDALONE_BOOT_ADB_HEAP_SIZE "0x30000")
    endif()
    list(APPEND _BOOT_STANDALONE_REQUIRED_CONFIGS
        "CONFIG_HEAP_SIZE=${_BOOT_STANDALONE_BOOT_ADB_HEAP_SIZE}"
    )
endif()

if(_BOOT_STANDALONE_ENABLE_BOOT_ADB_SYNC)
    if(_BOOT_STANDALONE_ENABLE_BOOT_ADB_BACKEND_CHERRYUSB)
        set(_BOOT_STANDALONE_BOOT_ADB_PAYLOAD_SIZE "51200")
    else()
        set(_BOOT_STANDALONE_BOOT_ADB_PAYLOAD_SIZE "65536")
    endif()
    list(APPEND _BOOT_STANDALONE_REQUIRED_CONFIGS
        "CONFIG_PSRAM_HEAP_SIZE=0x300000"
        "CONFIG_ADB_MAX_PAYLOAD_SIZE=${_BOOT_STANDALONE_BOOT_ADB_PAYLOAD_SIZE}"
        "CONFIG_FREERTOS_FAST_FUNC_SECTION=\".fast_text\""
    )
endif()

foreach(_boot_default_disabled_symbol CONSOLE LOG)
    _boot_standalone_config_has_assignment_in_configs(
        _boot_has_explicit_setting
        ${_boot_default_disabled_symbol}
        ${_BOOT_STANDALONE_CONFIG_SCAN_FILES}
    )

    if(NOT _boot_has_explicit_setting)
        list(APPEND _BOOT_STANDALONE_REQUIRED_CONFIGS
            "# CONFIG_${_boot_default_disabled_symbol} is not set"
        )
    endif()
endforeach()

if(_BOOT_STANDALONE_REQUIRED_CONFIGS)
    set(_BOOT_STANDALONE_REQUIRED_CONFIG_FILE
        "${CMAKE_BINARY_DIR}/misc/generated/boot_standalone_required.conf"
    )
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/misc/generated")
    file(WRITE "${_BOOT_STANDALONE_REQUIRED_CONFIG_FILE}" "")

    foreach(_boot_required_config IN LISTS _BOOT_STANDALONE_REQUIRED_CONFIGS)
        file(APPEND "${_BOOT_STANDALONE_REQUIRED_CONFIG_FILE}" "${_boot_required_config}\n")
    endforeach()

    list(APPEND CONFIG_FILES "${_BOOT_STANDALONE_REQUIRED_CONFIG_FILE}")
endif()

if(_BOOT_STANDALONE_SOC STREQUAL "venusa")
    set(_BOOT_STANDALONE_EXTRA_MODULES_DIRS "")
else()
    set(_BOOT_STANDALONE_EXTRA_MODULES_DIRS ${_BOOT_ARCS_BASE}/soc/arcs/hal)
endif()

set(LISTENAI_MODULES_DIR_LIST
    ${_BOOT_STANDALONE_EXTRA_MODULES_DIRS}
    ${_BOOT_ARCS_BASE}/modules/freertos
    ${_BOOT_ARCS_BASE}/modules/heap
    ${_BOOT_ARCS_BASE}/modules/chryusb
    ${_BOOT_ARCS_BASE}/modules/tinyusb
    ${_BOOT_ARCS_BASE}/modules/easylogger
    ${_BOOT_ARCS_BASE}/modules/letter-shell
    ${_BOOT_ARCS_BASE}/modules/fs
    ${_BOOT_ARCS_BASE}/boards
    ${_BOOT_ARCS_BASE}/drivers
    ${_BOOT_ARCS_BASE}/components
    ${BOOT_STANDALONE_UBOOT_ROOT}/src
)

find_package(listenai-cmake REQUIRED HINTS ${BOOT_STANDALONE_UBOOT_ROOT} ${_BOOT_ARCS_BASE})

project(${BOOT_STANDALONE_PROJECT_NAME} C CXX ASM)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

message(STATUS "boot target board: ${BOARD}")

listenai_include_directories(
    ${_BOOT_ARCS_BASE}/boards/${BOARD}
    ${_BOOT_ARCS_BASE}/soc/common/include
)

if(_BOOT_STANDALONE_SOC STREQUAL "venusa")
    # 创建 venus-a-hal 静态库 (driver + bsp, 不含 startup/freertos_hook)
    include(${_BOOT_ARCS_BASE}/soc/venusa/hal.cmake)
    # boot src 用 #include "chip.h" (不带 soc/ 前缀)。arcs 走 hal 内
    # include/bsp/chip.h；venusa 没有等价，把 soc/common/include/soc
    # 加到 include path，让 boot 端 #include "chip.h" 走 SDK 公共分发。
    listenai_include_directories(
        ${_BOOT_ARCS_BASE}/soc/common/include/soc
    )
endif()

set(BOOT_STANDALONE_BUILD ON)

# Boot 不引入板级 Kconfig，SoC select 链不生效，但 <soc/chip.h> 抽象需要
# CONFIG_SOC_<X> 宏完成头文件分发，因此在 cmake 层直接注入编译宏。
if(_BOOT_STANDALONE_SOC STREQUAL "venusa")
    set(CONFIG_SOC_VENUSA ON)
    add_compile_definitions(CONFIG_SOC_VENUSA=1)
else()
    set(CONFIG_SOC_ARCS ON)
    add_compile_definitions(CONFIG_SOC_ARCS=1)
    set(CONFIG_ARCS_AP_CORE ON)
endif()
set(CONFIG_HARTID 0)
# VenusA boot 跟 arcs boot 一致, 跑 AP 核 (BOOT_HARTID=0)。csk7002g6u
# /Kconfig.defconfig 默认 HARTID=1 是给 SDK app 用的, boot 必须 override
# 到 0 — 否则 venusa hal 内某些 #ifdef CONFIG_HARTID 走 CP 路径 (helloworld
# 跑 AP 时 CONFIG_HARTID=0, 跑 CP 时 CONFIG_HARTID=1; helloworld_ap.bin
# 实证 CONFIG_HARTID 必须跟 BOOT_HARTID 一致才能正确 boot)。
if(_BOOT_STANDALONE_SOC STREQUAL "venusa")
    # VenusA boot_f 路径不需要 FS/disk, letter-shell 省掉
    set(CONFIG_SDK_MODULE_EASYLOGGER ON)
else()
    set(CONFIG_FILE_SYSTEM ON)
    set(CONFIG_DISK_DRIVER ON)
    set(CONFIG_SDK_MODULE_LETTER_SHELL ON)
    set(CONFIG_SDK_MODULE_EASYLOGGER ON)
endif()

listenai_add_executable(${PROJECT_NAME})
target_link_options(${PROJECT_NAME} PRIVATE -Wl,--gc-sections)

if(DEFINED CONFIG_BOOT_ADB)
    # Recovery ADB needs TinyUSB state in SRAM, so use a neutral archive name.
    if(TARGET psram_tinyusb)
        set_target_properties(psram_tinyusb PROPERTIES OUTPUT_NAME boot_tinyusb)
    endif()
endif()

if(DEFINED CONFIG_LISA_SDMMC_DEVICE)
    # Standalone boot builds do not enable global whole-archive, so keep SDMMC.
    target_link_libraries(${PROJECT_NAME} PRIVATE
        -Wl,--whole-archive
        lisa_sdmmc_device
        -Wl,--no-whole-archive
    )
endif()

if(DEFINED CONFIG_BOOT_DISPLAY)
    # LISA_DEVICE_REGISTER 项只通过 .lisa_device_registry.* 段被引用，--gc-sections
    # 会把这些驱动 object 丢掉，所以这里强制 whole-archive 把注册项和 pinmux 弱符号留下。
    set(_boot_display_libs lisa_device lisa_display_device)
    if(DEFINED CONFIG_LISA_SPI_DEVICE)
        list(APPEND _boot_display_libs lisa_spi)
    endif()
    if(DEFINED CONFIG_LISA_GPIO_DEVICE)
        list(APPEND _boot_display_libs lisa_gpio_device)
    endif()
    if(DEFINED CONFIG_LISA_PWM)
        list(APPEND _boot_display_libs lisa_pwm)
    endif()
    target_link_libraries(${PROJECT_NAME} PRIVATE
        -Wl,--whole-archive
        ${_boot_display_libs}
        module_boards
        -Wl,--no-whole-archive
    )

    # display 驱动 + bus/panel/pinmux 塞不下 SRAM，整体搬到 PSRAM。
    foreach(_lib IN LISTS _boot_display_libs)
        listenai_code_relocate(LIBRARY ${_lib} LOCATION PSRAM)
    endforeach()
endif()

if(_BOOT_STANDALONE_SOC STREQUAL "venusa")
    listenai_add_linker_memory(
        FILE ${BOOT_STANDALONE_UBOOT_ROOT}/linker/boot-venusa-memory.ld
        SORT_KEY "05-boot"
    )
else()
    listenai_add_linker_memory(
        FILE ${BOOT_STANDALONE_UBOOT_ROOT}/linker/boot-wifi-memory.ld
        SORT_KEY "05-boot"
    )
endif()

listenai_add_linker_section(
    FILE ${BOOT_STANDALONE_UBOOT_ROOT}/linker/boot-components.ld
    SLOT COMPONENTS
    SORT_KEY "05-boot"
)

if(CONFIG_BOOT_FEATURES)
    listenai_add_linker_section(
        FILE ${BOOT_STANDALONE_UBOOT_ROOT}/linker/boot-features.ld
        SLOT ROM
        SORT_KEY "05-boot"
    )
endif()

set(BOOT_STANDALONE_FLASH_BASE 0x30000000)

if(_BOOT_STANDALONE_SOC STREQUAL "venusa")
    # VenusA (CSK7002G6U): MEM_* 完全交给 Kconfig select 链决定:
    #   BOARD_VENUSA_RD_EVB select SOC_CSK7002G6U -> SOC_SERIES_CSK70XX ->
    #   SOC_VENUSA, csk70xx/csk7002g6u/Kconfig.defconfig 给出 SRAM/PSRAM/
    #   FLASH base+size 默认值。cmake 这里只注入 BOARD 名和 boot 自定义的
    #   stack/heap (cmake 写 listenai_compile_definitions 跟 autoconf.h
    #   两个 -D 来源冲突会触发 redefined warning, 留给 Kconfig 单源头)。
    set(BOOT_STANDALONE_FLASH_SIZE 0x3F000)
    set(BOOT_STANDALONE_CONFIG_BASE 0x3003d000)
    listenai_compile_definitions(
        CONFIG_BOARD_NAME="${BOARD}"
    )
else()
    set(BOOT_STANDALONE_FLASH_SIZE 0x3F000)
    set(BOOT_STANDALONE_CONFIG_BASE 0x3003d000)
    listenai_compile_definitions(
        CONFIG_BOARD_NAME="${BOARD}"
        CONFIG_ARCS_AP_CORE=1
        CONFIG_HARTID=0
        CONFIG_MEM_SRAM_BASE=0x20050000
        CONFIG_MEM_SRAM_SIZE=0x60000
        CONFIG_MEM_FLASH_BASE=${BOOT_STANDALONE_FLASH_BASE}
        CONFIG_MEM_FLASH_SIZE=${BOOT_STANDALONE_FLASH_SIZE}
        CONFIG_MEM_ILM_BASE=0x00080000
        CONFIG_MEM_ILM_SIZE=0x4000
        CONFIG_MEM_DLM_BASE=0x00100000
        CONFIG_MEM_DLM_SIZE=0x2000
        CONFIG_MEM_IPC_BASE=0x2004E000
        CONFIG_MEM_IPC_SIZE=0x2000
        CONFIG_MEM_INTERRUPT_STACK_SIZE=0x1800
        CONFIG_MEM_HEAP_SIZE=512
    )
endif()

set(_BOOT_STANDALONE_FALLBACK_DEFINITIONS "")
set(_BOOT_STANDALONE_GENERATED_CONFIG "${CMAKE_BINARY_DIR}/.config")

_boot_standalone_config_has_assignment(
    _BOOT_STANDALONE_HAS_LSFS_MAX_NUMBER
    LSFS_MAX_NUMBER
    "${_BOOT_STANDALONE_GENERATED_CONFIG}"
)
if(NOT _BOOT_STANDALONE_HAS_LSFS_MAX_NUMBER)
    list(APPEND _BOOT_STANDALONE_FALLBACK_DEFINITIONS CONFIG_LSFS_MAX_NUMBER=8)
endif()

_boot_standalone_config_has_assignment(
    _BOOT_STANDALONE_HAS_EASYLOGGER_LINE_BUF_SIZE
    EASYLOGGER_LINE_BUF_SIZE
    "${_BOOT_STANDALONE_GENERATED_CONFIG}"
)
if(NOT _BOOT_STANDALONE_HAS_EASYLOGGER_LINE_BUF_SIZE)
    list(APPEND _BOOT_STANDALONE_FALLBACK_DEFINITIONS CONFIG_EASYLOGGER_LINE_BUF_SIZE=256)
endif()

if(_BOOT_STANDALONE_FALLBACK_DEFINITIONS)
    listenai_compile_definitions(${_BOOT_STANDALONE_FALLBACK_DEFINITIONS})
endif()

if(_BOOT_STANDALONE_ENABLE_BOOT_ADB_SYNC AND _BOOT_STANDALONE_ENABLE_BOOT_ADB_BACKEND_CHERRYUSB)
    # Match the fast boot reference by keeping the USB RX/TX hot path out of XIP.
    _boot_standalone_relocate_files(ITCM
        adb_device.c
        usb_dc_musb.c
        usbd_core.c
    )
    _boot_standalone_relocate_files(DTCM
        usb_dc_musb.c
        usbd_core.c
    )
    _boot_standalone_relocate_files(SRAM_TEXT
        adb.c
        adb_services.c
        adb_sync.c
        adb_sync_ext_disk.c
        adb_sync_stage.c
        disk_access.c
        fs_env.c
        lisa_sdmmc_arcs.c
        lsfs.c
        lsfs_fat.c
        sdmmc.c
        usb_glue_lisa.c
        usb_osal_freertos.c
    )
    _boot_standalone_relocate_files(SRAM_RODATA
        adb_device.c
        adb_sync.c
        lisa_sdmmc_arcs.c
        lsfs.c
        lsfs_fat.c
        usb_dc_musb.c
        usbd_core.c
    )
endif()

listenai_set_linker_script(${_BOOT_ARCS_BASE}/soc/common/system.ld)

set(BOOT_STANDALONE_TARGET "${PROJECT_NAME}")
set(BOOT_STANDALONE_BIN_PATH "${CMAKE_BINARY_DIR}/${PROJECT_NAME}.bin")

if(_BOOT_STANDALONE_ENABLE_BOOT_SECOND_STAGE)
    add_custom_command(
        TARGET ${PROJECT_NAME} POST_BUILD
        COMMAND ${Python3_EXECUTABLE}
                ${BOOT_STANDALONE_UBOOT_ROOT}/test/check_stage2_no_flash_xip.py
                --relf ${PROJECT_NAME}.relf
                --symb ${PROJECT_NAME}.symb
                --lst ${PROJECT_NAME}.lst
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    )
endif()
