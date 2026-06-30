#include "adb_shell_handshake.h"

#include <string.h>

bool boot_adb_shell_handshake_arg_match(const uint8_t *args, const char *code)
{
    if (args == NULL || code == NULL || args[0] == '\0' || code[0] == '\0') {
        return false;
    }

    return strncmp((const char *)args, code, strlen(code)) == 0;
}
