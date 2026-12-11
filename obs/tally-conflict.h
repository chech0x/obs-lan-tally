#pragma once
#include <stdbool.h>
/* Never translate a request to reuse an arbitrary occupant into a stop. */
enum tally_conflict { TALLY_CANCEL, TALLY_ALTERNATE, TALLY_REUSE };
static inline enum tally_conflict tally_conflict_decide(bool verified,enum tally_conflict requested){
    if(requested==TALLY_REUSE)return verified?TALLY_REUSE:TALLY_CANCEL;
    return requested==TALLY_ALTERNATE?TALLY_ALTERNATE:TALLY_CANCEL;
}
