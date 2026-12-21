/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The smallest useful host: it gives a script one C function, runs the
** script, and calls a function the script defined (docs/embedding/c-api.md).
** Usage: embed-c <script.tork>
*/
#include <stdio.h>

#include "tork.h"
#include "tork_compile.h"
#include "tork_lib.h"

/* add(a, b) from Tork: two numbers in, their sum out. */
static int add(tk_State *L)
{
    tk_pushnumber(L, tkL_checknumber(L, 1) + tkL_checknumber(L, 2));
    return 1;
}

int main(int argc, char **argv)
{
    char src[4096];
    size_t len;
    FILE *f;
    tk_State *L;
    int status;
    if (argc != 2 || (f = fopen(argv[1], "rb")) == NULL) {
        fprintf(stderr, "usage: embed-c <script.tork>\n");
        return 2;
    }
    len = fread(src, 1, sizeof src, f);
    fclose(f);
    if (len == sizeof src) {
        fprintf(stderr, "embed-c: script too large\n");
        return 2;
    }

    L = tkL_newstate();
    tk_openlibs(L);
    tk_pushcfunction(L, add, "add");
    tk_setglobal(L, "add");

    /* Compile and run the script; on failure the message is on the top. */
    status = tk_loadstring(L, "=script", src, len, TK_GLOBALSINDEX);
    if (status == TK_OK)
        status = tk_pcall(L, 0, 0, TK_NOHANDLER);

    /* Call the script's greet("C") and print what it returns. */
    if (status == TK_OK) {
        tk_getglobal(L, "greet");
        tk_pushstring(L, "C");
        status = tk_pcall(L, 1, 1, TK_NOHANDLER);
        if (status == TK_OK)
            printf("%s\n", tk_tostring(L, -1));
    }
    if (status != TK_OK)
        fprintf(stderr, "%s\n", tk_tostring(L, -1));
    tk_close(L);
    return status == TK_OK ? 0 : 1;
}
