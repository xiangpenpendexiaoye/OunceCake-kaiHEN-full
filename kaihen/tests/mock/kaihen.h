#pragma once

/* Host stand-in for libkaihen; see tests/mock/switch.h. */

#include <switch.h>

typedef struct {
    u32 protocol_version;
} HenStatus;

Result kaihenGetRoSession(Service *out);
Result kaihenOpenHomebrewSession(Service *ro, Service *out);
Result henGetStatus(Service *s, HenStatus *out);
Result henGetLoaderRoot(Service *s, Handle *out);
