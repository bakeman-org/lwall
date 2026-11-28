#ifndef LWALL_IPC_H
#define LWALL_IPC_H

#include <glib.h>

int lwall_ipc_start(const char *path);
void lwall_ipc_stop(void);
const char *lwall_ipc_default_path(void);
gboolean lwall_ipc_active(const char *path);
gboolean lwall_ipc_quit_and_wait(const char *path, guint timeout_ms);
int lwall_ipc_command(const char *path, const char *cmd, char *resp,
                      size_t resp_sz);

#endif
