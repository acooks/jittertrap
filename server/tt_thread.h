#ifndef TT_THREAD_H
#define TT_THREAD_H

int tt_thread_restart(char * iface);
int intervals_thread_init(void);

/* The multicast groups on the interface now */
struct jt_msg_mcast;
void tt_thread_get_mcast(struct jt_msg_mcast *msg);


#endif
