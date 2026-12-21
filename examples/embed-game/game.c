/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** A game host: entities are userdata with fields and methods, the game's
** API is a module scripts import, and each frame calls the script's update
** and then runs the tasks due (docs/library/task.md, docs/embedding/c-api.md).
** Usage: embed-game <game.tork>
*/
#include <stdio.h>
#include <string.h>

#include "tork.h"
#include "tork_compile.h"
#include "tork_lib.h"

#define ENTITY_TAG 1
#define FRAMES 20
#define DT 0.1

typedef struct Entity {
    char name[16];
    double x, y;
} Entity;

static int frame;

static Entity *checkentity(tk_State *L, int narg)
{
    return (Entity *)tkL_checkudatatagged(L, narg, ENTITY_TAG);
}

/* entity.move(dx, dy) */
static int entity_move(tk_State *L)
{
    Entity *e = checkentity(L, 1);
    e->x += tkL_checknumber(L, 2);
    e->y += tkL_checknumber(L, 3);
    return 0;
}

/* entity.x, entity.y and entity.name read the C struct; anything else is
   a method. */
static int entity_index(tk_State *L)
{
    Entity *e = checkentity(L, 1);
    const char *key = tkL_checkstring(L, 2);
    if (strcmp(key, "x") == 0)
        tk_pushnumber(L, e->x);
    else if (strcmp(key, "y") == 0)
        tk_pushnumber(L, e->y);
    else if (strcmp(key, "name") == 0)
        tk_pushstring(L, e->name);
    else if (strcmp(key, "move") == 0)
        tk_pushcfunction(L, entity_move, "move");
    else
        tk_pushnil(L);
    return 1;
}

/* Game.spawn(name, x, y) -> Entity */
static int game_spawn(tk_State *L)
{
    const char *name = tkL_checkstring(L, 1);
    Entity *e = (Entity *)tk_newuserdatatagged(L, sizeof *e, ENTITY_TAG);
    snprintf(e->name, sizeof e->name, "%s", name);
    e->x = tkL_checknumber(L, 2);
    e->y = tkL_checknumber(L, 3);
    return 1;
}

/* Game.frame() -> the current frame number */
static int game_frame(tk_State *L)
{
    tk_pushnumber(L, frame);
    return 1;
}

/* The module `import Game` binds. */
static int opengame(tk_State *L)
{
    static const tkL_Reg fns[] = {{"spawn", game_spawn}, {"frame", game_frame}, {NULL, NULL}};
    tk_newtable(L);
    tkL_register(L, NULL, fns);
    return 1;
}

static int run(tk_State *L, const char *path)
{
    char src[8192];
    size_t len;
    FILE *f = fopen(path, "rb");
    int status;
    if (f == NULL)
        return -1;
    len = fread(src, 1, sizeof src, f);
    fclose(f);
    if (len == sizeof src)
        return -1;
    status = tk_loadstring(L, "=game", src, len, TK_GLOBALSINDEX);
    /* The script is a module: its public names come back in a table. */
    if (status == TK_OK)
        status = tk_pcall(L, 0, 1, TK_NOHANDLER);
    if (status != TK_OK)
        return status;
    for (frame = 1; frame <= FRAMES && status == TK_OK; frame++) {
        tk_getfield(L, -1, "update");
        tk_pushnumber(L, DT);
        status = tk_pcall(L, 1, 0, TK_NOHANDLER);
        /* Tasks wake on game time; a step has no time budget here. */
        if (status == TK_OK)
            tk_taskstep(L, frame * DT, 0);
    }
    return status;
}

int main(int argc, char **argv)
{
    tk_State *L;
    int status;
    if (argc != 2) {
        fprintf(stderr, "usage: embed-game <game.tork>\n");
        return 2;
    }
    L = tkL_newstate();
    tk_openlibs(L);
    tkL_openrequire(L);

    /* Entities: a metatable for the tag, so every new one gets it. */
    tk_newtable(L);
    tk_pushcfunction(L, entity_index, "__index");
    tk_setfield(L, -2, "__index");
    tk_pushstring(L, "Entity");
    tk_setfield(L, -2, "__type");
    tk_setuserdatametatable(L, ENTITY_TAG);
    tkL_registermodule(L, "Game", opengame);

    status = run(L, argv[1]);
    if (status < 0)
        fprintf(stderr, "embed-game: cannot read %s\n", argv[1]);
    else if (status != TK_OK)
        fprintf(stderr, "%s\n", tk_tostring(L, -1));
    tk_close(L);
    return status == TK_OK ? 0 : 1;
}
