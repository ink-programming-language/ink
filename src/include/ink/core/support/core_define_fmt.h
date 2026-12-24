#ifndef INK_CORE_SUPPORT_CORE_DEFINE_FMT_H
#define INK_CORE_SUPPORT_CORE_DEFINE_FMT_H

#include "ink/core/support/core_define.h"

#include <spdlog/fmt/fmt.h>

// Formatted assertion variants accept a fmt format string followed by optional arguments: INK_CHECK_MSGF(Ready, "id={}", Id).
// Targets including this header must link spdlog::spdlog so bundled fmt inherits no-exceptions definitions.
#if INK_ENABLE_ASSERTIONS
#define INK_CHECK_MSGF(Expression, ...) INK_DETAIL_CHECK(Expression, ::fmt::format(__VA_ARGS__))
#define INK_ENSURE_MSGF(Expression, ...) INK_DETAIL_ENSURE(Expression, false, ::fmt::format(__VA_ARGS__))
#define INK_ENSURE_ALWAYS_MSGF(Expression, ...) INK_DETAIL_ENSURE(Expression, true, ::fmt::format(__VA_ARGS__))
#else
#define INK_CHECK_MSGF(Expression, ...) static_cast<void>(0)
#define INK_ENSURE_MSGF(Expression, ...) static_cast<bool>(Expression)
#define INK_ENSURE_ALWAYS_MSGF(Expression, ...) static_cast<bool>(Expression)
#endif

#endif
