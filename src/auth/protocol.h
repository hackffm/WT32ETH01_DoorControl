#pragma once

#include <Arduino.h>

bool protocolInput(uint8_t *data, size_t len, uint8_t *answer, size_t *anslen, int sourceid);

// Checks and uses up the one-time ticket handed out by command 'L'
bool protocolUseListTicket(const char *ticket);
