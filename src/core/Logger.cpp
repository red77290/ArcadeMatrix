#include "Logger.h"

#if AM_CAP_COMPACT_LOGGING
LogLevel Logger::currentLevel = LOG_LEVEL_INFO;
#elif defined(CORE_DEBUG_LEVEL)
LogLevel Logger::currentLevel = static_cast<LogLevel>(CORE_DEBUG_LEVEL);
#else
LogLevel Logger::currentLevel = LOG_LEVEL_INFO;
#endif
