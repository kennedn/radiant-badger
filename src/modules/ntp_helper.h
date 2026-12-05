#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

bool ntp_helper_restore_time(void);
void ntp_helper_sync_time_async(void);
void ntp_helper_rearm_rtc_timer(void);
void ntp_helper_sync_time(void);

#ifdef __cplusplus
}
#endif
