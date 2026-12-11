#ifndef OBS_TALLY_IPC_H
#define OBS_TALLY_IPC_H
#include <stdbool.h>
#include <stdint.h>
#include <windows.h>

struct tally_peer { DWORD pid; uint8_t nonce[16]; };
struct tally_ipc;
typedef void (*tally_ipc_stop_cb)(void *user);
struct tally_ipc *tally_ipc_open(uint16_t port,tally_ipc_stop_cb callback,void *user);
void tally_ipc_close(struct tally_ipc *ipc);
bool tally_ipc_probe(uint32_t addr_host_order,uint16_t port,struct tally_peer *peer);
bool tally_ipc_request_stop(uint32_t addr_host_order,uint16_t port,const struct tally_peer *peer);
#endif
