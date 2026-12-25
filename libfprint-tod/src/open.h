#ifndef LIBFPRINT_TOD_OPEN_H
#define LIBFPRINT_TOD_OPEN_H

#include <stdint.h>
#include <stdbool.h>
#include "device.h"

#define SHUTDOWN_TIMEOUT_SECS 5

void register_host_process_monitor(FpiDeviceTudor *tdev);

void open_device(FpiDeviceTudor *tdev, GAsyncReadyCallback callback, gpointer user_data);
void close_device(FpiDeviceTudor *tdev, bool orphan_host, GAsyncReadyCallback callback, gpointer user_data);

//Restarts the host process if it isn't running (it crashed, or was closed for suspend), so that an action can carry on.
//Returns false if the action was cancelled, the host is fine, or it keeps dying; the callback isn't called in this case.
#define HOST_RECOVERY_MAX_ATTEMPTS 3
#define HOST_RECOVERY_WINDOW_SECS 60

struct host_recovery {
    int num_attempts;
    gint64 last_time;
};

bool recover_host(FpiDeviceTudor *tdev, struct host_recovery *recovery, GAsyncReadyCallback callback, gpointer user_data);

void fpi_device_tudor_probe(FpDevice *dev);
void fpi_device_tudor_open(FpDevice *dev);
void fpi_device_tudor_close(FpDevice *dev);

#endif