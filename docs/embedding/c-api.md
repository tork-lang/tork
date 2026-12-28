# C API

The public headers are `tork.h` (the runtime), `tork_lib.h` (library
helpers) and `tork_compile.h` (the compiler). Each function is documented in
its header.

## Stack indices

The C API is 1-based, like the language:

- In a C function called with `n` arguments, the arguments are at indices
  `1...n`. `tk_gettop(L)` returns the number of values on the frame's stack,
  so the valid absolute indices are `1...tk_gettop(L)`.
- Negative indices count from the top: `-1` is the top value, `-2` the one
  below it.
- `tk_settop(L, n)` sets the number of values on the stack to `n`, filling
  with nil or dropping values. `tk_settop(L, 0)` empties it.
- Pseudo-indices (`TK_REGISTRYINDEX`, `TK_GLOBALSINDEX`, `tk_upvalueindex(i)` for the current C
  closure's upvalues, with `i` starting at 1) are large negative constants
  outside the range of any real stack, so they never collide with
  top-relative indices.
- Array keys passed to `tk_rawgeti`/`tk_rawseti` and upvalue indices are
  1-based, matching `xs[1]` in Tork.
- `tk_load`'s `env` and `tk_pcall`'s `errfunc` are always stack indices:
  `TK_GLOBALSINDEX` selects the thread's globals, and `TK_NOHANDLER` (0)
  means no message handler.
- Library errors number arguments from 1: `tkL_argerror(L, 1, ...)` reports
  `#1`.

## Reading numbers

`tk_tonumberx(L, idx, &ok)` reads a number or converts a numeric string without
changing the value on the stack. It sets `ok` to 1 on success; otherwise it
returns 0 and sets `ok` to 0. A numeric zero is a successful read, so use `ok`
to distinguish it from a failed conversion. Existing number values preserve
negative zero and NaN; NaN also counts as a successful read.

`tk_isnumber(L, idx)` reports whether the same conversion succeeds.
`tk_tonumber(L, idx)` performs it without a success flag, equivalent to passing
`NULL` as `ok`. The separate `integer` type is not converted by these functions;
read it with `tk_tointegerx`.

## Functions

```c
/* State */
tk_State *tk_newstate(tk_Alloc alloc, void *ud, const tk_Config *cfg);
void      tk_close(tk_State *L);
tk_State *tk_newthread(tk_State *L);
void      tk_openlibs(tk_State *L);
void      tk_sandbox(tk_State *L);
void      tk_sandboxthread(tk_State *T);

/* Loading and calling */
int  tk_load(tk_State *L, const char *chunkname, const char *bytecode, size_t size, int env);  /* env: an index, or TK_GLOBALSINDEX */
int  tk_pcall(tk_State *L, int nargs, int nresults, int errfunc);  /* errfunc: an index, or TK_NOHANDLER */
void tk_call(tk_State *L, int nargs, int nresults);
int  tk_resume(tk_State *T, tk_State *from, int nargs);
int  tk_yield(tk_State *L, int nresults);
void tk_error(tk_State *L);                      /* raises the value on top */
void tk_abort(tk_State *L);                      /* stops L with TK_ERRABORT, uncatchable (internals/threads.md) */
void tk_rethrow(tk_State *L, int status);        /* re-raises a caught failure, keeping its status */

/* Stack */
int  tk_gettop(tk_State *L);
void tk_settop(tk_State *L, int idx);
void tk_pushvalue(tk_State *L, int idx);
void tk_remove(tk_State *L, int idx);
void tk_insert(tk_State *L, int idx);
int  tk_checkstack(tk_State *L, int n);

/* Push and read */
void tk_pushnil(tk_State *L);
void tk_pushboolean(tk_State *L, int b);
void tk_pushnumber(tk_State *L, double n);
void tk_pushinteger(tk_State *L, int64_t i);
void tk_pushvector(tk_State *L, float x, float y, float z);
void tk_pushlstring(tk_State *L, const char *s, size_t len);
void tk_pushstring(tk_State *L, const char *s);
const char *tk_pushfstring(tk_State *L, const char *fmt, ...);
void tk_pushcclosure(tk_State *L, tk_CFunction fn, const char *name, int nup);
void tk_pushcclosurek(tk_State *L, tk_CFunction fn, const char *name, int nup, tk_Continuation k);
void tk_pushlightuserdata(tk_State *L, void *p, uint32_t tag);
int         tk_type(tk_State *L, int idx);
int         tk_toboolean(tk_State *L, int idx);
double      tk_tonumberx(tk_State *L, int idx, int *ok);
int64_t     tk_tointegerx(tk_State *L, int idx, int *ok);
const float*tk_tovector(tk_State *L, int idx);
const char *tk_tolstring(tk_State *L, int idx, size_t *len);
void       *tk_touserdatatagged(tk_State *L, int idx, int tag);

/* Tables */
void tk_createtable(tk_State *L, int narr, int nhash);
int  tk_gettable(tk_State *L, int idx);
int  tk_getfield(tk_State *L, int idx, const char *k);
int  tk_rawgeti(tk_State *L, int idx, int64_t n);
void tk_settable(tk_State *L, int idx);
void tk_setfield(tk_State *L, int idx, const char *k);
void tk_rawseti(tk_State *L, int idx, int64_t n);
int  tk_next(tk_State *L, int idx);
int  tk_getmetatable(tk_State *L, int idx);
void tk_setmetatable(tk_State *L, int idx);
void tk_freeze(tk_State *L, int idx);
void tk_settablemethods(tk_State *L);   /* pops the table of table methods (language/values.md), or nil */
int  tk_gettablemethods(tk_State *L);   /* pushes it, or nil; returns its type */

/* Finalizers (internals/gc.md) */
void tk_addfinalizer(tk_State *L, int idx);          /* register the table at idx; its metatable's finalizer runs */
int  tk_hasfinalizers(tk_State *L);                  /* pending finalizers waiting to run */
int  tk_runfinalizers(tk_State *L, double budget);   /* returns the number still pending */
void tk_setfinalizererror(tk_State *L, tk_CFunction handler);

/* Userdata and buffers. A userdata header is 16 bytes: an 8-bit tag and a
   24-bit length in one word, then the metatable; payloads of 16 MB or more
   keep their length in 8 more bytes. */
void *tk_newuserdatatagged(tk_State *L, size_t size, int tag);
void  tk_setuserdatadtor(tk_State *L, int tag, tk_Destructor dtor);   /* tk_Destructor: void (*)(void *payload) */
void  tk_setuserdatametatable(tk_State *L, int tag);   /* shared per tag */
void *tk_newbuffer(tk_State *L, size_t size);

/* References */
int  tk_ref(tk_State *L, int idx);
void tk_unref(tk_State *L, int ref);
void tk_getref(tk_State *L, int ref);

/* Host method calls: obj.m() on userdata reaches the metatable's __namecall
   with the method name available as a string atom, so the host can switch on
   an integer instead of comparing strings */
const char *tk_namecallatom(tk_State *L, int *atom);   /* the atom from tk_Callbacks.useratom */

/* Callbacks */
typedef struct tk_Callbacks {
    void *userdata;
    void (*interrupt)(tk_State *L, int gc);
    void (*panic)(tk_State *L, int status);
    void (*userthread)(tk_State *parent, tk_State *T);    /* created; parent NULL when destroyed */
    int16_t (*useratom)(const char *s, size_t len);
    double (*clock)(tk_State *L);                         /* monotonic seconds, for os.clock and tk_clock */
    tk_Hook debugbreak, debugstep, debuginterrupt;
    void (*debugprotectederror)(tk_State *L);
    void (*onallocate)(tk_State *L, void *block, size_t osize, size_t nsize, uint8_t memcat, int type, int tag);
    void (*onfree)(tk_State *L, void *block);             /* internals/values.md */
    void (*preresume)(tk_State *T);
    void (*postresume)(tk_State *T);
    void (*userfinalizer)(tk_State *L, tk_State *T);      /* the finalizer thread, made */
} tk_Callbacks;
tk_Callbacks *tk_callbacks(tk_State *L);

/* Debugging, profiling, coverage */
int  tk_getinfo(tk_State *L, int level, const char *what, tk_Debug *ar);  /* options s l n a u p f */
int  tk_usesexport(tk_State *L, int idx);   /* a main chunk declaring public names */
void tk_disasm(tk_State *L, int idx);       /* pushes a Tork function's bytecode listing, for tools */
int  tk_stackdepth(tk_State *L);
int  tk_getargument(tk_State *L, int level, int n);
const char *tk_getlocal(tk_State *L, int level, int n);
const char *tk_setlocal(tk_State *L, int level, int n);
const char *tk_getupvalue(tk_State *L, int funcindex, int n);
const char *tk_setupvalue(tk_State *L, int funcindex, int n);
const void *tk_upvalueid(tk_State *L, int funcindex, int n);   /* a shared variable's identity, or NULL */
int  tk_upvaluejoin(tk_State *L, int f1, int n1, int f2, int n2);   /* f1's upvalue n1 shares f2's n2 */
int  tk_breakpoint(tk_State *L, int funcindex, int line, int enabled);
int  tk_atbreakpoint(tk_State *L);
void tk_singlestep(tk_State *L, int enabled);
int  tk_break(tk_State *L);
void tk_callhook(tk_State *L, tk_Hook hook, void *userdata);
const char *tk_debugtrace(tk_State *L);     /* pushed */
void tk_getcoverage(tk_State *L, int funcindex, void *ctx, tk_Coverage cb);
void tk_heapdump(tk_State *L, void *ctx, tk_HeapWriter writer, const char *(*category)(tk_State *L, uint8_t memcat));

/* Functions */
void tk_clonefunction(tk_State *L, int idx);   /* new closure sharing the prototype */
void tk_cleartable(tk_State *L, int idx);
```

The rest of the C API, under the `tk_` prefix with 1-based indices;
`tork.h` and `tork_lib.h` document each function:

```c
/* States and threads */
tk_State *tk_mainthread(tk_State *L);
void tk_resetthread(tk_State *L);  int tk_isthreadreset(tk_State *L);
void *tk_getthreaddata(tk_State *L);  void tk_setthreaddata(tk_State *L, void *data);
tk_Alloc tk_getallocf(tk_State *L, void **ud);
void tk_setmemorycage(tk_State *L, tk_CageAlloc alloc, void *ud);   /* internals/values.md */

/* Stack, values, strings */
void tk_rawcheckstack(tk_State *L, int n);
void tk_xmove(tk_State *from, tk_State *to, int n);  void tk_xpush(tk_State *from, tk_State *to, int idx);
unsigned tk_tounsignedx(tk_State *L, int idx, int *ok);  void tk_pushunsigned(tk_State *L, unsigned n);
int  tk_pushthread(tk_State *L);
tk_State *tk_tothread(tk_State *L, int idx);   /* the thread at idx, or NULL; keep it reachable while using it */
const char *tk_tolstringatom(tk_State *L, int idx, size_t *len, int *atom);
void *tk_tolightuserdatatagged(tk_State *L, int idx, uint32_t tag);  int tk_lightuserdatatag(tk_State *L, int idx);

/* Tables and environments */
int  tk_rawgetfield(tk_State *L, int idx, const char *k);  void tk_rawsetfield(tk_State *L, int idx, const char *k);
int  tk_rawgetptagged(tk_State *L, int idx, void *p, uint32_t tag);  void tk_rawsetptagged(tk_State *L, int idx, void *p, uint32_t tag);
int  tk_rawiter(tk_State *L, int idx, int iter);
void tk_setreadonly(tk_State *L, int idx, int enabled);  int tk_getreadonly(tk_State *L, int idx);
void tk_setsafeenv(tk_State *L, int idx, int enabled);
void tk_clonetable(tk_State *L, int idx);
void tk_getfenv(tk_State *L, int idx);  int tk_setfenv(tk_State *L, int idx);

/* Calls and coroutines */
int  tk_cpcall(tk_State *L, tk_CFunction fn, void *ud);
int  tk_callyieldable(tk_State *L, int nargs, int nresults);
int  tk_pcallyieldable(tk_State *L, int nargs, int nresults, int errfunc);
int  tk_resumeerror(tk_State *T, tk_State *from);
int  tk_costatus(tk_State *L, tk_State *co);   /* TK_CORUN, TK_COSUS, TK_CONOR, TK_COFIN, TK_COERR */

/* Userdata */
void *tk_newuserdatadtor(tk_State *L, size_t size, tk_Destructor dtor);
void  tk_setuserdatatag(tk_State *L, int idx, int tag);
tk_Destructor tk_getuserdatadtor(tk_State *L, int tag);
const char *tk_getuserdataname(tk_State *L, int tag);
void tk_setlightuserdataname(tk_State *L, int tag, const char *name);
const char *tk_getlightuserdataname(tk_State *L, int tag);
int  tk_registeruserdatadirectaccess(tk_State *L, int tag, tk_UserdataDirectAccess get,
                                     tk_UserdataDirectAccess set, tk_UserdataDirectNamecall namecall);
void tk_registeruserdatadirectfieldget(tk_State *L, int tag, const char *field, tk_UserdataDirectFieldGet fn);
void tk_setuserdatamark(tk_State *L, int tag, tk_UserdataMark markfn);   /* internals/gc.md */
void tk_setembeddergc(tk_State *L, tk_EmbedderGc fn);
int  tk_weakref(tk_State *L, int idx);  int tk_weakunref(tk_State *L, int ref);  int tk_getweakref(tk_State *L, int ref);

/* Misc */
int64_t tk_allocationrate(tk_State *L);
void tk_setpointerencodekey(tk_State *L, uint64_t a, uint64_t b, uint64_t c, uint64_t d);
uintptr_t tk_encodepointer(tk_State *L, uintptr_t p);   /* a keyed permutation: four Feistel rounds */
```

`tork_lib.h` has the library helpers as `tkL_*`: registration
(`tkL_register` with an optional library name), argument checks and
optional arguments for every value type, `tkL_checkoption`,
`tkL_newmetatable`, `tkL_checkudata`, `tkL_checkudatatagged`,
`tkL_getmetafield`, `tkL_callmeta`, `tkL_findtable`, `tkL_where`,
`tkL_error`, `tkL_tolstring`, `tkL_typename`, `tkL_traceback`, and the
string buffer `tkL_Strbuf`, whose characters move from an inline buffer to
a buffer object on the stack when they outgrow it.

`tkL_register` creates a separate C closure for each entry and assigns it
through the ordinary field-setting rules, including `__newindex` and readonly
checks. The target stays on the stack while registration runs; a setter may
allocate, grow the stack or raise an error.

### Host functions with labels

A host function whose name lists its parameter labels, as Swift writes a
function's name, binds labeled arguments as a Tork function does
([Argument labels](../language/functions.md#argument-labels)):

```c
tk_pushcfunction(L, text, "Text(_:style:color:width:)");
/* Text("25:00", width: 120) calls text with "25:00", nil, nil, 120 */
```

- The list names every parameter the function receives, in order, `_` for
  one without a label. A method's receiver is its first parameter:
  `"animate(_:_:_:duration:)"` is called as
  `node.animate("width", 120, duration: 0.2)`.
- A parameter that a call leaves out arrives as nil, or is absent when no
  later argument is given (`tk_gettop` counts up to the last one given).
- An argument that has no parameter (its label matches none, and no
  parameter without a label is left) arrives after the parameters, in the
  order written, as an extra argument of a call without labels does. A
  function that takes no extras can report a misspelled label by checking
  that `tk_gettop` is at most its parameter count.
- A name without `(` takes its arguments in order, as every function did
  before. Library functions take theirs in order.
- The name is not copied. With labels, it must stay valid and unchanged
  while the state is open: a call site caches its binding by the name's
  address.
- `tkL_register` uses an entry's name as its field too, so a labeled
  function is registered with `tk_pushcfunction` and stored under its plain
  name: `tk_setfield(L, -2, "Text")`.
- Errors and stack traces show the whole name. A definition file declares
  the function with a labeled function type
  ([Definition files](../toolchain/check.md#definition-files)).

```c
/* GC, memory, interrupts */
int  tk_gc(tk_State *L, int what, int arg);
void tk_setmemcat(tk_State *L, int category);
size_t tk_totalbytes(tk_State *L, int category);
void tk_setinterrupt(tk_State *L, tk_Interrupt fn);
void tk_requestinterrupt(tk_State *L);

/* Task scheduler (optional task library, library/task.md) */
int  tk_opentask(tk_State *L);                            /* tork_lib.h, with the other libraries */
int  tk_taskstep(tk_State *L, double now, double budget);
double tk_tasknext(tk_State *L);                          
int  tk_taskcurrent(tk_State *L);                         /* reference to the running task */
int  tk_taskresume(tk_State *L, int task, int nresults);  /* results on the top of L; 0 if it no longer waits */
int  tk_taskfail(tk_State *L, int task);                  /* error on the top of L; 0 if it no longer waits */
void tk_settaskerror(tk_State *L, tk_CFunction handler);  /* called with the error and the task */
```

Compiler:

```c
typedef struct tkc_Constant {  /* a library member's value: type TK_TNONE leaves it unknown */
    int type; int b; double n; int64_t i; float v[3]; const char *s; size_t len;
} tkc_Constant;
typedef struct tkc_Options {
    int optimize; int debuginfo;
    const char *const *builtins_off; /* "lib.name" calls not compiled as builtins */
    tk_Alloc alloc; void *ud;   /* all compiler memory; NULL uses realloc/free */
    int coverage;               /* 1: statements, 2: also expressions */
    int repl; const char *const *plainnames;   /* the REPL's mode */
    void (*declared)(void *ud, const char *name, int plain); void *declaredud;
    /* host options */
    const char *const *mutableglobals;   /* paths through them are never cached, members never builtins */
    const char *vectorlib, *vectorctor;  /* vectorlib.vectorctor(...) is Vector's builtin */
    const char *vectortype;              /* another name of Vector in `is` */
    const char *const *knownlibs;        /* at level 2, their members fold to libconstant's values */
    void (*libconstant)(void *ud, const char *library, const char *member, tkc_Constant *k);
    void *libconstantud;
    int vectorprecision;                 /* 0: vectors are floats */
    int (*submodule)(void *ud, const char *ns, const char *name);   /* a namespace's modules */
    void *submoduleud;
    int strip;                           /* 1: strip debug names, lines, and local info */
    const char *(*importpath)(void *ud, const char *path);   /* rewrite import paths */
    void *importpathud;
    int check_contracts;                 /* 1: emit runtime assertions for @requires/@ensures */
} tkc_Options;
char *tkc_compile(const char *src, size_t len, const char *chunkname,
                  const tkc_Options *opt, size_t *outsize);   /* bytecode, or an encoded error */
void  tkc_free(char *bytecode);
```

In REPL mode, `plainnames` also accepts `Module.Member` spellings to retain
selective imports from earlier entries. `declared` reports a selection with
that qualified spelling and `plain = 1`, borrowing the string for the callback
only. A host should stage these selections and retain them after the entry
succeeds, discarding reports from speculative or failed compilations. The
host removes a retained selection when a later declaration binds its member
name. The command's REPL does this internally; the options structure is unchanged.

`submodule` tells the compiler which names are a namespace's modules
([Sub-modules](../language/modules.md#sub-modules)): it returns 1 when `name`
is a module of the namespace `ns`, such as `Money` of `Store`. Then
`import Store.Money` binds that module, and calls through it, or through
`Store.Money` after `import Store`, are plain calls, as through `import Name`.
A host that registers namespaces answers it for every compile, as the checker's
host does for `import Store.Money`; NULL means no namespaces.

`tkc_compile` returns a buffer except when even the error buffer cannot be
allocated (in which case it returns `NULL` and sets `*outsize = 0`). A failed
compile returns a buffer that `tk_load` turns into the compile error, so hosts
handle one error path.

**Stack.** Source nested deeper than 1000 levels is a compile error, never
a C stack overflow ([Compiler](../internals/compiler.md)). At that depth a compile needs under
384 KB of C stack, so a host that compiles untrusted source on its own
thread gives that thread at least 512 KB.

**Allocation callbacks.** `onallocate` and `onfree` cost nothing while
unset: a host sets them through the pointer a fresh `tk_callbacks(L)` call
returns, which arms the allocator's reporting paths; the end of a
collection cycle disarms them again when both are unset.

## Structs

The C API moves values without copying them: `tk_getfield`, `tk_pushvalue` or
an argument gives a host the script's own [struct](../language/types.md)
instance, not a copy. A host that stores one, or changes one it was given,
copies its properties first, or the script sees the change. Setting a struct
as a function's environment is an error.

## Direct userdata access

Direct userdata access, reached from the interpreter's ordinary field and
method paths:

- **Field getters.** `tk_registeruserdatadirectfieldget(L, tag, field,
  fn)` puts `fn` in the tag's dispatch table (in the global state, one per
  tag), a table of field names whose values hold the getter's pointer bytes.
  `TGETF` on a userdata looks the name up there through the instruction's
  node cache and runs `fn(payload, result)` with no call
  frame; `fn` writes the value with `tk_userdatadirectfield_set*`. A getter
  takes precedence over `__index`.
- **Callbacks.** `tk_registeruserdatadirectaccess(L, tag, get, set,
  namecall)` replaces the metamethods the tag's metatable has at that
  moment. `get` and `set` run in the C frame the `__index` or `__newindex`
  function would (its arguments on the stack, so its errors name it), with
  the payload, the key's atom (`tk_Callbacks.useratom`) and a 16-bit slot
  the instruction keeps (word 1's node half; 0 at first, and shared by every
  tag). For `namecall`, `SELF` puts a trampoline in the method register; the
  `CALL` runs it as the `__namecall` function, so it may yield.
- **Method names.** For a userdata with `__namecall`, `SELF` leaves in the
  method's register an internal value holding the name and its own
  position; the `CALL`, whose slow path sees a value that is not a
  function, fetches `__namecall` (or the trampoline) and sets the name
  then. A method call among the arguments, which run between the two,
  cannot change the name the outer call sees, while `SELF` stays before
  the arguments, where table method calls are fastest.

## Debugging

The debugger interface:

- **Hooks.** `debugbreak`, `debugstep` and `debuginterrupt` run with the
  thread stopped at an instruction: the frame shows that instruction
  (`currentline`), and the hook may use the API on the frame, break, yield
  or raise. `tk_callhook` runs a hook on a thread stopped at a yield or a
  break, with `ar->userdata`.
- **Breakpoints.** `tk_breakpoint(L, f, line, on)` finds the first line at
  or after `line` with instructions in `f` or the functions it defines,
  and patches `BREAK` over the opcode byte of every instruction on that
  line, there and in the functions it defines; the prototype keeps the
  opcodes underneath (a byte per word, made on the first breakpoint).
  Code walkers (line tables, the disassembler) read through it.
- **Breaking.** `tk_break(L)` from a hook stops the thread there:
  `tk_resume` returns `TK_BREAK`, and the next resume runs the instruction
  again, its hook first (two hook runs per breakpoint that breaks). From a C function, `return tk_break(L)` stops after it, as a
  yield of no values. A break propagates where a yield does; a coroutine
  resumed from Tork that breaks runs `debuginterrupt` on its resumer, which
  breaks too.
- **Single-stepping.** `tk_singlestep(T, 1)` makes `debugstep` run before
  each instruction `T` runs. While any thread steps, `BREAK` covers every
  instruction of every prototype (those loaded meanwhile too); its handler
  runs `debugstep` only for a stepping thread, and `debugbreak` instead at
  a breakpoint, so a step hook never sees `BREAK`. When the last thread
  stops stepping (or is collected) the opcodes come back, keeping the
  breakpoints: the prototype's opcode byte per word keeps a breakpoint bit.
- **Protected errors.** `debugprotectederror` runs when an error is about
  to be caught, before its frames unwind: by a `do`/`catch` or `try?`
  handler, by `pcall` or `xpcall`, or by a protected call a yield may cross.
  It may use the API on those frames. It may break only at a protected call
  a yield may cross; elsewhere a break is ignored. An error that reaches a
  host's own `tk_pcall` (outside any coroutine) does not run it: that is
  the host's to handle, as with the message handler.
- **Locals and upvalues.** `tk_getlocal`, `tk_setlocal` number the locals
  live at the frame's instruction from 1, in the order they started; they
  need debug level 2 ([Bytecode file format](../internals/bytecode-format.md)). `tk_getupvalue` and `tk_setupvalue` work on any
  function; names need debug level 2, else they are "". `tk_getargument`
  reads parameters and varargs. A thread stopped at a break or yield is
  read by calling these on it; a host that must not grow that thread's stack
  unprotected reads it inside `tk_cpcall` on the thread (its frames are one
  level deeper there) and moves the values out with `tk_xmove`.
- **Shared variables.** A closure captures a `let` by value and a `var` it
  or another closure assigns by a shared cell. `tk_upvalueid(L, f, n)` returns
  that cell's identity, equal for every closure sharing the variable, or NULL
  for a value capture, a C function or no upvalue `n`. `tk_upvaluejoin(L, f1,
  n1, f2, n2)` makes `f1`'s upvalue `n1` share `f2`'s `n2`; both must be
  shared cells of Tork functions. It returns 1, or 0 and changes nothing. It
  allocates nothing. A host that reloads code joins a new closure's
  variables to the old closure's this way, so both see one variable.
- **Coverage.** Coverage level 1 puts a `COVERAGE` counter before every
  statement, level 2 before every expression too.
  `tk_getcoverage` gives each function's hits per line: the largest count
  on the line, -1 where nothing counts.
- **Traces and heap dumps.** `tk_debugtrace` pushes a short trace (the
  first and last ten frames). `tk_heapdump` writes JSON:
  `{"objects":{id:{"type","cat","size","refs":[id...]}...},"roots":{"mainthread","registry","globals"},"stats":{"size","categories":{cat:{"name","size"}}}}`,
  with ids from `tk_encodepointer` and sizes including each object's parts.
