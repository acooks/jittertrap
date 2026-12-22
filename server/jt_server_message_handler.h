#ifndef JT_SERVER_MSG_HANDLER_H
#define JT_SERVER_MSG_HANDLER_H

int jt_server_tick(void);

/* Handle the messages that waited for a capture, once it is done. To be called
 * regularly on the websocket thread, also when there are no clients. */
void jt_srv_handle_deferred(void);

/* In server-main.c: have the websocket thread go round its loop now. With no
 * clients it can otherwise sleep for many seconds. For any thread. */
void wake_service_loop(void);

/* Handle a message from a client, identified by any pointer unique to it.
 * *reply is set to a message for that client only, to free(), or NULL. */
int jt_server_msg_receive(const void *client, char *in, int len, char **reply);
void jt_server_client_closed(const void *client);

int jt_srv_send_iface_list(void);
int jt_srv_send_select_iface(void);
int jt_srv_send_netem_params(void);
int jt_srv_send_sample_period(void);
int jt_srv_send_pcap_config(void);
int jt_srv_send_pcap_status(void);
int jt_srv_send_video_init(void);  /* Send video_init message with codec info */
int jt_srv_send_vlc_status(void);  /* Send VLC passthrough status */
void jt_srv_set_client_addr(const char *addr);  /* Set current client IP for VLC passthrough */
int jt_srv_resume(void);
int jt_srv_pause(void);
int jt_srv_is_ready(void);  /* Returns 1 if server is RUNNING, 0 otherwise */
#endif
