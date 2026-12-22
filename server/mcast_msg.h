#ifndef MCAST_MSG_H
#define MCAST_MSG_H

#include "mcast_table.h"

struct jt_msg_mcast;

/* Fill in the message from the table, as far as there is room: groups in order
 * of address, each with a limited share of the members and senders */
void mcast_msg_fill(struct jt_msg_mcast *m, const struct mcast_table *t,
                    uint64_t now_ms);

#endif
