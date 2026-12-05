/*
 * nanonet_client.h — find, validate or load the NanoNET service from a
 * NanoApps app. Link nanonet_client.c into your app.
 *
 *   const char *err;
 *   nanonet_api_t *net = nanonet_connect(&err);
 *   if (!net) show(err);
 *   nano_log_attach(net->log);          // optional: log into the shared ring
 */
#ifndef NANONET_CLIENT_H
#define NANONET_CLIENT_H
#include "nanonet.h"

/* Returns the running service, loading /Library/NanoNet/nanonet.hbapp first
   if none is running in this boot, or NULL with a short English reason in
   *err. Call from the UI task. Cheap when the service is already running. */
nanonet_api_t *nanonet_connect(const char **err);

/* Same, but only finds a running instance; never loads one. */
nanonet_api_t *nanonet_find(void);

/* Optional helper for apps built with the nano7 libc: registers the unload
   hook that returns every malloc pool of the app to the OS. Call first thing
   in lv_app_main. */
void nanonet_app_heap_init(void);

#endif
