/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** A host with nothing but libtork's public headers, built without the
** compiler (TORK_NO_COMPILER), that runs a bundle from `tork build`
** (docs/toolchain/build.md): bundle_host <file.tkb> [args...].
*/
#include <stdio.h>
#include <stdlib.h>

#include "tork.h"
#include "tork_lib.h"
#include "tork_math.h"

int main(int argc, char **argv)
{
    FILE *f;
    char *data;
    long size;
    int i, status;
    tk_State *L;
    if (argc < 2 || (f = fopen(argv[1], "rb")) == NULL)
        return 2;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    rewind(f);
    data = (char *)malloc((size_t)size);
    if (data == NULL || fread(data, 1, (size_t)size, f) != (size_t)size)
        return 2;
    fclose(f);
    L = tkL_newstate();
    tk_openlibs(L);
    tork_open_math(L);
    tkL_openrequire(L);
    status = tkL_loadbundle(L, data, (size_t)size);
    free(data);
    if (status == TK_OK) {
        for (i = 2; i < argc; i++)
            tk_pushstring(L, argv[i]);
        status = tk_pcall(L, argc - 2, 0, TK_NOHANDLER);
    }
    if (status != TK_OK)
        fprintf(stderr, "%s\n", tk_tostring(L, -1));
    tk_close(L);
    return status == TK_OK ? 0 : 1;
}
