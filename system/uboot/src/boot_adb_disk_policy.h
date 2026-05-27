#ifndef __BOOT_ADB_DISK_POLICY_H__
#define __BOOT_ADB_DISK_POLICY_H__

/* Install boot's policy (boot area protection + upgrade-mode gating) into
 * the linked ADB sync backend. Call once before bringing up ADB sync. */
void boot_adb_disk_policy_register(void);

#endif
