#ifndef LWALL_I3_IPC_H
#define LWALL_I3_IPC_H

#include <glib.h>

int i3_ipc_init(const char *map_spec, int workspace_pin);
void i3_ipc_stop(void);

#endif
