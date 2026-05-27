///! ARCS SDK Bluetooth 组件 FFI 绑定
///! 映射 lisa_bluetooth.h

// ════════════════════════════════════════════════════════════════════
// 蓝牙枚举
// ════════════════════════════════════════════════════════════════════

pub const DiscoveryType = enum(u32) {
    general = 0,
    limited = 1,
};

pub const BtProfile = enum(i32) {
    a2dp = 0,
    hfp = 1,
};

// ════════════════════════════════════════════════════════════════════
// 蓝牙地址结构 (gap_bdaddr_t 的简化映射)
// ════════════════════════════════════════════════════════════════════

pub const BdAddr = extern struct {
    addr: [6]u8 = .{ 0, 0, 0, 0, 0, 0 },
    addr_type: u8 = 0,
};

pub const MAX_DISCOVERED_DEVICES: u8 = 10;

pub const DiscoveryInfo = extern struct {
    addr: BdAddr,
    clk_off: u16,
    rssi: i8,
    mode: u8,
    cod: u32,
    name_len: u8,
    name: [248]u8,
};

// ════════════════════════════════════════════════════════════════════
// 回调类型
// ════════════════════════════════════════════════════════════════════

pub const DiscoveryCallback = ?*const fn (*const DiscoveryInfo) callconv(.C) void;
pub const EnableCmpCallback = ?*const fn (u16) callconv(.C) void;
pub const BleConnCallback = ?*const fn (u8, u16, *const BdAddr) callconv(.C) void;
pub const BleDiscCallback = ?*const fn (u8, u16, u16) callconv(.C) void;
pub const BleBondCallback = ?*const fn (u8, u8, u8) callconv(.C) void;
pub const BleKeyReqCallback = ?*const fn (u8, u8, u32) callconv(.C) void;
pub const BtClassicConnCallback = ?*const fn (u8, u16, *const BdAddr) callconv(.C) void;
pub const BtClassicDiscCallback = ?*const fn (u8, u16, u16) callconv(.C) void;
pub const BtClassicAvrcpCallback = ?*const fn (u8, u8) callconv(.C) void;
pub const BtClassicProfileCallback = ?*const fn (u8, i32, bool) callconv(.C) void;

// ════════════════════════════════════════════════════════════════════
// extern C 函数声明
// ════════════════════════════════════════════════════════════════════

// 初始化
pub extern fn lisa_bluetooth_init(cb: EnableCmpCallback) callconv(.C) i32;

// BLE 发现与连接
pub extern fn lisa_bluetooth_inquiry_start(mode: DiscoveryType, max_count: u8) callconv(.C) i32;
pub extern fn lisa_bluetooth_connect_by_name(name: [*:0]const u8) callconv(.C) i32;
pub extern fn lisa_bluetooth_connect_by_index(index: u8) callconv(.C) i32;
pub extern fn lisa_bluetooth_get_discovered_devices(list: *?[*]const DiscoveryInfo, count: *u8) callconv(.C) i32;
pub extern fn lisa_bluetooth_clear_discovered_devices() callconv(.C) void;

// BLE 回调注册
pub extern fn lisa_bluetooth_register_discovery_callback(cb: DiscoveryCallback) callconv(.C) void;
pub extern fn lisa_ble_register_conn_cb(cb: BleConnCallback) callconv(.C) void;
pub extern fn lisa_ble_register_disc_cb(cb: BleDiscCallback) callconv(.C) void;
pub extern fn lisa_ble_register_bond_cb(cb: BleBondCallback) callconv(.C) void;
pub extern fn lisa_ble_register_key_req_cb(cb: BleKeyReqCallback) callconv(.C) void;
pub extern fn lisa_ble_key_confirm(conidx: u8, accept: u8, passkey: u32) callconv(.C) void;

// BT Classic 回调注册
pub extern fn lisa_bt_classic_register_conn_cb(cb: BtClassicConnCallback) callconv(.C) void;
pub extern fn lisa_bt_classic_register_disc_cb(cb: BtClassicDiscCallback) callconv(.C) void;
pub extern fn lisa_bt_classic_register_avrcp_cb(cb: BtClassicAvrcpCallback) callconv(.C) void;
pub extern fn lisa_bt_classic_register_profile_cb(cb: BtClassicProfileCallback) callconv(.C) void;
