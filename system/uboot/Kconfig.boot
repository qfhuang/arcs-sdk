#
# Boot standalone Kconfig defaults that must stay local to the boot image build.
#

config BOOT_STANDALONE
    bool
    default y

config LINK_OPTION_LISTENAI_LIBRARY_GROUP
    bool
    default y

config ARCS_HAL_EXT_RAM_SECTION
    string
    default ".ramcode"

config MEM_PSRAM_BASE
    hex
    default 0x28000000

config MEM_PSRAM_SIZE
    hex
    default 0x00800000

# BOARD_* shim: standalone build 接住 boot_standalone.cmake 注入的
# CONFIG_BOARD_<X>=y。super build 走 boards/<name>/Kconfig 正本, 不
# source 本文件, 避免与正本同名重复定义双触发 select 链。
config BOARD_ARCS_EVB
    bool "Target board is arcs_evb (set by boot_standalone.cmake)"

config BOARD_ARCS_MINI
    bool "Target board is arcs_mini (set by boot_standalone.cmake)"

config BOARD_VENUSA_RD_EVB
    bool "Target board is venusa_rd_evb (set by boot_standalone.cmake)"
    select SOC_CSK7002G6U
