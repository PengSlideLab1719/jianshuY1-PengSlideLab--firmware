#pragma once
#include <Arduino.h>

#define LOG_ERR(tag, ...) do { Serial.printf("Y1 CrossMux %s: ", tag); Serial.printf(__VA_ARGS__); Serial.println(); } while (false)
#define LOG_INF(tag, ...) LOG_ERR(tag, __VA_ARGS__)
#define LOG_DBG(tag, ...) do {} while (false)
