#pragma once
bool wp_wifi_request(const char *key);
void wp_wifi_cancel(const char *token);
bool wp_wifi_active();
void wp_wifi_tick();
