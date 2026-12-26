/* t_text.c - see t_text.h. */
#include "t_text.h"

void t_label(g_sink *o, uint32_t fidx, uint32_t block) {
    g_put(o, ".L");
    g_put_u64(o, fidx);
    g_put(o, "_");
    g_put_u64(o, block);
}

bool t_sym_ok(const char *name, uint32_t len) {
    if (len == 0 || (len >= 2 && name[0] == '.' && name[1] == 'L')) return false;
    for (uint32_t k = 0; k < len; k++) {
        unsigned char c = (unsigned char)name[k];
        if (c < 0x20 || c == 0x7f || c == '"' || c == '\\' || c == '@') return false;
    }
    return true;
}

void t_put_sym(g_sink *o, const char *name, uint32_t len) {
    bool plain = len > 0 && !(name[0] >= '0' && name[0] <= '9') && name[0] != '.';
    for (uint32_t k = 0; k < len && plain; k++) {
        char c = name[k];
        plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.';
    }
    if (!plain) g_put(o, "\"");
    g_putn(o, name, len);
    if (!plain) g_put(o, "\"");
}
