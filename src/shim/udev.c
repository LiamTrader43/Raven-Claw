/* libudev: report an empty device tree. The cabinet's light guns and I/O
 * board are found through udev; on Windows, input will instead come from a
 * dedicated input layer (not yet written), so enumeration finds nothing and
 * the hot-plug monitor never fires. */
#include "lx.h"
#include "registry.h"

static int g_dummy;
static int g_monitor_fd = -1;

static SYSV void *sh_udev_new(void) { return &g_dummy; }
static SYSV void *sh_udev_unref(void *u) { return NULL; }
static SYSV void *sh_udev_enumerate_new(void *u) { return &g_dummy; }
static SYSV void *sh_udev_enumerate_unref(void *e) { return NULL; }
static SYSV int sh_udev_enumerate_add_match_subsystem(void *e, const char *s) { return 0; }
static SYSV int sh_udev_enumerate_add_match_property(void *e, const char *k, const char *v) { return 0; }
static SYSV int sh_udev_enumerate_scan_devices(void *e) { return 0; }
static SYSV void *sh_udev_enumerate_get_list_entry(void *e) { return NULL; }
static SYSV void *sh_udev_list_entry_get_next(void *l) { return NULL; }
static SYSV const char *sh_udev_list_entry_get_name(void *l) { return NULL; }
static SYSV void *sh_udev_device_new_from_syspath(void *u, const char *p) { return NULL; }
static SYSV void *sh_udev_device_new_from_devnum(void *u, char t, uint64_t d) { return NULL; }
static SYSV void *sh_udev_device_unref(void *d) { return NULL; }
static SYSV const char *sh_udev_device_get_devnode(void *d) { return NULL; }
static SYSV const char *sh_udev_device_get_subsystem(void *d) { return NULL; }
static SYSV const char *sh_udev_device_get_sysname(void *d) { return NULL; }
static SYSV const char *sh_udev_device_get_action(void *d) { return NULL; }
static SYSV const char *sh_udev_device_get_property_value(void *d, const char *k) { return NULL; }
static SYSV uint64_t sh_udev_device_get_devnum(void *d) { return 0; }
static SYSV void *sh_udev_monitor_new_from_netlink(void *u, const char *n) { return &g_dummy; }
static SYSV int sh_udev_monitor_filter_add_match_subsystem_devtype(void *m, const char *s, const char *t) { return 0; }
static SYSV int sh_udev_monitor_enable_receiving(void *m) { return 0; }
static SYSV int sh_udev_monitor_get_fd(void *m) {
    if (g_monitor_fd < 0) {
        /* A pipe nobody writes to: poll()/select() never report it readable. */
        HANDLE r, w;
        if (CreatePipe(&r, &w, NULL, 0)) {
            g_monitor_fd = fd_alloc(FDK_PIPE);
            if (g_monitor_fd >= 0) fd_get(g_monitor_fd)->h = r;
        }
    }
    return g_monitor_fd;
}
static SYSV void *sh_udev_monitor_receive_device(void *m) { return NULL; }
static SYSV void *sh_udev_monitor_unref(void *m) { return NULL; }

static const shim_entry k_udev[] = {
    SHIM(udev_new), SHIM(udev_unref), SHIM(udev_enumerate_new), SHIM(udev_enumerate_unref),
    SHIM(udev_enumerate_add_match_subsystem), SHIM(udev_enumerate_add_match_property),
    SHIM(udev_enumerate_scan_devices), SHIM(udev_enumerate_get_list_entry), SHIM(udev_list_entry_get_next),
    SHIM(udev_list_entry_get_name), SHIM(udev_device_new_from_syspath), SHIM(udev_device_new_from_devnum),
    SHIM(udev_device_unref), SHIM(udev_device_get_devnode), SHIM(udev_device_get_subsystem),
    SHIM(udev_device_get_sysname), SHIM(udev_device_get_action), SHIM(udev_device_get_property_value),
    SHIM(udev_device_get_devnum), SHIM(udev_monitor_new_from_netlink),
    SHIM(udev_monitor_filter_add_match_subsystem_devtype), SHIM(udev_monitor_enable_receiving),
    SHIM(udev_monitor_get_fd), SHIM(udev_monitor_receive_device), SHIM(udev_monitor_unref),
};

SHIM_TABLE(udev) { REGISTER_TABLE(k_udev); }
