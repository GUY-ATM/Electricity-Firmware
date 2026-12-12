#ifndef __FW_LOG_H__
#define __FW_LOG_H__

#include <Arduino.h>

/* 由 battery_ino.ino 定义；true 为详细日志。 */
extern bool g_log_verbose;

#define LOGV(...)   do { if (g_log_verbose) Serial.printf(__VA_ARGS__); } while (0)
#define LOGVLN(x)   do { if (g_log_verbose) Serial.println(x); } while (0)
#define LOGI(...)   do { Serial.printf(__VA_ARGS__); } while (0)
#define LOGILN(x)   do { Serial.println(x); } while (0)
#define LOGE(...)   do { Serial.printf(__VA_ARGS__); } while (0)
#define LOGELN(x)   do { Serial.println(x); } while (0)

#endif
