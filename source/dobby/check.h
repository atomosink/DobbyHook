#pragma once

/*
 * Dobby assertion helpers.
 *
 * CHECK* assertions are always compiled in; DCHECK* are compiled out unless
 * DOBBY_DEBUG is defined. A failed assertion logs through plog (logcat on
 * Android) and aborts. Dobby logging itself is plog directly - use the
 * PLOGD/PLOGI/PLOGW/PLOGE/PLOGF macros from <plog/Log.h>.
 */

#include <stdlib.h>

#define PLOG_OMIT_LOG_DEFINES
#include <plog/Log.h>

#define DOBBY_FATAL(fmt, ...)                                                                                          \
  do {                                                                                                                 \
    PLOGF.printf(fmt, ##__VA_ARGS__);                                                                                  \
    abort();                                                                                                           \
  } while (0)

#define CHECK_WITH_MSG(condition, message)                                                                             \
  do {                                                                                                                 \
    if (!(condition))                                                                                                  \
      DOBBY_FATAL("Check failed: %s.\n", message);                                                                     \
  } while (0)

#define CHECK(condition) CHECK_WITH_MSG(condition, #condition)

#ifdef DOBBY_DEBUG

#define DCHECK_WITH_MSG(condition, message)                                                                            \
  do {                                                                                                                 \
    if (!(condition))                                                                                                  \
      DOBBY_FATAL("%s", message);                                                                                      \
  } while (0)
#define DCHECK(condition) DCHECK_WITH_MSG(condition, #condition)

#define CHECK_OP(name, op, lhs, rhs)                                                                                   \
  do {                                                                                                                 \
    if (!((lhs)op(rhs)))                                                                                               \
      DOBBY_FATAL(" Check failed: %s.\n", #lhs " " #op " " #rhs);                                                      \
  } while (0)

#define DCHECK_OP(name, op, lhs, rhs)                                                                                  \
  do {                                                                                                                 \
    if (!((lhs)op(rhs)))                                                                                               \
      DOBBY_FATAL("%s", "");                                                                                           \
  } while (0)

#else

#define CHECK_OP(name, op, lhs, rhs)                                                                                   \
  do {                                                                                                                 \
    bool _cond = (lhs)op(rhs);                                                                                         \
    CHECK_WITH_MSG(_cond, #lhs " " #op " " #rhs);                                                                      \
  } while (0)

#define DCHECK_WITH_MSG(condition, message) ((void)0)

#endif

#define CHECK_EQ(lhs, rhs) CHECK_OP(EQ, ==, lhs, rhs)
#define CHECK_NE(lhs, rhs) CHECK_OP(NE, !=, lhs, rhs)
#define CHECK_LE(lhs, rhs) CHECK_OP(LE, <=, lhs, rhs)
#define CHECK_LT(lhs, rhs) CHECK_OP(LT, <, lhs, rhs)
#define CHECK_GE(lhs, rhs) CHECK_OP(GE, >=, lhs, rhs)
#define CHECK_GT(lhs, rhs) CHECK_OP(GT, >, lhs, rhs)
#define CHECK_NULL(val) CHECK((val) == NULL)
#define CHECK_NOT_NULL(val) CHECK((val) != NULL)

#ifdef DOBBY_DEBUG
#define DCHECK_EQ(lhs, rhs) DCHECK_OP(EQ, ==, lhs, rhs)
#define DCHECK_NE(lhs, rhs) DCHECK_OP(NE, !=, lhs, rhs)
#define DCHECK_GT(lhs, rhs) DCHECK_OP(GT, >, lhs, rhs)
#define DCHECK_GE(lhs, rhs) DCHECK_OP(GE, >=, lhs, rhs)
#define DCHECK_LT(lhs, rhs) DCHECK_OP(LT, <, lhs, rhs)
#define DCHECK_LE(lhs, rhs) DCHECK_OP(LE, <=, lhs, rhs)
#define DCHECK_NULL(val) DCHECK((val) == NULL)
#define DCHECK_NOT_NULL(val) DCHECK((val) != NULL)
#define DCHECK_IMPLIES(lhs, rhs) DCHECK_WITH_MSG(!(lhs) || (rhs), #lhs " implies " #rhs)
#else
#define DCHECK(condition) ((void)0)
#define DCHECK_EQ(v1, v2) ((void)0)
#define DCHECK_NE(v1, v2) ((void)0)
#define DCHECK_GT(v1, v2) ((void)0)
#define DCHECK_GE(v1, v2) ((void)0)
#define DCHECK_LT(v1, v2) ((void)0)
#define DCHECK_LE(v1, v2) ((void)0)
#define DCHECK_NULL(val) ((void)0)
#define DCHECK_NOT_NULL(val) ((void)0)
#define DCHECK_IMPLIES(v1, v2) ((void)0)
#endif

#define UNIMPLEMENTED() DOBBY_FATAL("unimplemented code!!!\n")
#define UNREACHABLE() DOBBY_FATAL("unreachable code!!!\n")
