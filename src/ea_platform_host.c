/* Platform hooks for host (Linux/macOS) builds, used by host_test. */
#include "ea_internal.h"

#include <string.h>

void ea_platform_default_mac(char out[18])
{
    strcpy(out, "02:00:00:00:00:01");
}

int ea_platform_mdns_start(const ea_device_t *device)
{
    (void)device;
    return 0;
}

void ea_platform_log_start(void)
{
}

void ea_platform_set_clock(uint32_t epoch_seconds, const char *timezone)
{
    /* A test must not change the clock of the machine it runs on. */
    (void)epoch_seconds;
    (void)timezone;
}
