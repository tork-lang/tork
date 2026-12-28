/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Registered AOT backends for `tork build --aot --backend=<name>`.
*/
#include <string.h>

#include "aot_backend.h"
#include "backends/tork2c/tork2c.h"

static const AotBackend *const registered_backends[] = {
    &aot_backend_tork2c
};

const AotBackend *aot_backend_default(void)
{
    return registered_backends[0];
}

const AotBackend *const *aot_backends_all(uint32_t *nout)
{
    if (nout)
        *nout = (uint32_t)(sizeof(registered_backends) / sizeof(registered_backends[0]));
    return registered_backends;
}

const AotBackend *aot_backend_find(const char *name)
{
    uint32_t i, n = 0;
    const AotBackend *const *all = aot_backends_all(&n);
    if (!name || !name[0])
        return aot_backend_default();
    for (i = 0; i < n; i++) {
        if (strcmp(all[i]->name, name) == 0)
            return all[i];
        if (all[i]->alias && strcmp(all[i]->alias, name) == 0)
            return all[i];
    }
    return NULL;
}
