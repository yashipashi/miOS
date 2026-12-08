/* mapple: system description for the XNU port (devonn, MT6855). Timeouts as in the stock (non-workqueue)
 * MediaTek configuration. */
#if !defined(SYSINFO_H)
#define SYSINFO_H
#define MAX_HW_TIME_US                              (5000000)
#define DEVICES_WATCHDOG_POWER_ON_SLEEP_TIMEOUT     (10000)
#define DEVICES_WATCHDOG_POWER_OFF_SLEEP_TIMEOUT    (3600000)
#define WAIT_TRY_COUNT                              (100000)
#define SYS_RGX_DEV_NAME                            "pvrsrvkm"
#endif
