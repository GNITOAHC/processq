#pragma once

#define MAX_PATH_LEN 512
#define MAX_CMD_LEN  512

/* Lifecycle timing (proposed defaults; see README "Timing"). */
#define MONITOR_POLL_INTERVAL_MS 500   /* idle monitor checks its row this often */
#define AUTO_RESTART_DELAY_MS    5000  /* delay before an automatic restart (interruptible) */
#define STOP_GRACE_MS            5000  /* SIGTERM -> SIGKILL escalation */
#define CLI_ACK_TIMEOUT_MS       15000 /* how long stop/restart wait for acknowledgement */
#define CLI_ACK_POLL_MS          200   /* CLI polling interval while waiting */
