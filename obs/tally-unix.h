#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
int tally_unix_start(bool alternate);
void tally_unix_stop(void);
bool tally_unix_active(void);
int tally_health(void);
bool tally_rotate_key(bool confirmed);
bool tally_key_changed(void);
bool tally_recovery_pending(void);
size_t tally_url(bool mdns,uint8_t *out,size_t capacity);
size_t tally_qr(bool mdns,uint8_t *out,size_t capacity);
void tally_ui_show(void);
void tally_ui_close(void);
#ifdef __cplusplus
}
#endif
