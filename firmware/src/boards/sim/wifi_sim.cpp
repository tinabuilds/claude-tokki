// Sim stand-in for wifi.cpp: no radio.
#include "wifi.h"

void wifi_init(void) {}
bool wifi_connected(void) { return false; }
bool wifi_config_cmd(const char* json) { (void)json; return false; }
