/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Tork build configuration (docs/embedding/README.md). Every macro can also be set on
** the compiler command line.
**
**   TORK_NO_COMPILER        build without the compiler (docs/embedding/README.md)
**   TORK_NO_TASK            build without the task scheduler (docs/embedding/README.md)
**   TORK_NO_LIB_<NAME>      leave out one standard library
**   TORK_USE_COMPUTED_GOTO  computed-goto dispatch where the compiler has it
**   TORK_ASSERT             internal consistency checks (slow; for testing)
*/
#ifndef TORKCONF_H
#define TORKCONF_H

/* Computed-goto dispatch (docs/internals/instructions.md): on by default where the C
   compiler has it; define it to 0 for the standard switch. */
#ifndef TORK_USE_COMPUTED_GOTO
#if defined(__GNUC__) || defined(__clang__)
#define TORK_USE_COMPUTED_GOTO 1
#else
#define TORK_USE_COMPUTED_GOTO 0
#endif
#endif

/* Linkage of the public API. A shared build can define it to export
   symbols. */
#ifndef TORK_API
#define TORK_API extern
#endif

#endif
