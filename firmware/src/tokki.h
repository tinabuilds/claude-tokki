#pragma once
#include <stdint.h>

// Claude Tokki extras pushed by the macOS daemon. Every BLE write is one JSON
// object; a "k" field picks the kind (absent = the usage payload, see data.h):
//   {"k":"p","id":..,"t":tool,"d":detail,"w":folder,"cf":0|1}  permission card
//   {"k":"pc","id":..}                                          drop that card
//   {"k":"ss","r":[[name,state,tokens_k,max_k],...]}            sessions page
// Board → Mac answers go out on the TX characteristic: {"pa":id,"v":"y"|"n"}.

struct PermCard {
    char id[12];
    char tool[32];
    char detail[200];
    char where[32];      // project folder
    bool confined;       // session ignores hook grants: only N works here
};

enum session_state_t : uint8_t {
    SESSION_IDLE = 0,
    SESSION_RUNNING = 1,
    SESSION_WAITING = 2,
};

#define SESSION_ROWS 4

struct SessionRow {
    char name[28];
    uint8_t state;
    int tokens_k;        // context in use, thousands of tokens
    int max_k;           // context window, thousands
};

struct SessionList {
    int count;
    SessionRow rows[SESSION_ROWS];
};
