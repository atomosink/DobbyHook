#pragma once

#include "dobby.h"
#include "dobby/types.h"
#include "dobby/platform_features.h"
#include "dobby/platform_detect_macro.h"
#include "dobby/utility_macro.h"

// Logging is plog directly: PLOGD/PLOGI/PLOGW/PLOGE/PLOGF (printf-style via
// .printf()). PLOG_OMIT_LOG_DEFINES keeps the PLOG_* family only.
#define PLOG_OMIT_LOG_DEFINES
#include <plog/Log.h>
#include "dobby/check.h"