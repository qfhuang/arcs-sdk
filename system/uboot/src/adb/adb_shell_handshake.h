#pragma once

#include <stdbool.h>
#include <stdint.h>

bool boot_adb_shell_handshake_arg_match(const uint8_t *args, const char *code);
