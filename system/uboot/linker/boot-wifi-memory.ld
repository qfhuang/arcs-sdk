/* WIFI shared RAM 256KB。boot 阶段 WiFi 未上电整段闲置，独立成 region
 * 借给 .boot_f.scratch（CMN_RAM1 99.95% 满放不下）。 */
WIFI_RAM(rw) : ORIGIN = 0x20000000, LENGTH = 0x40000
