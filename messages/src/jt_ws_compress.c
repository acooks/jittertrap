/*
 * jt_ws_compress.c - compressed websocket messages (see jt_ws_compress.h)
 */

#include <stdlib.h>
#include <zlib.h>

#include "jt_ws_compress.h"

/*
 * Preset dictionary for JitterTrap JSON messages.
 *
 * Dictionary should contain strings most likely to appear in messages,
 * with the most common strings at the END (zlib prioritizes end of dictionary).
 *
 * Structure: Less common -> More common (left to right)
 */
const char jt_ws_dictionary[] =
	/* Common IP prefixes and network values */
	"192.168.10.0.172.16.fe80:::ffff:"
	/* Protocol names */
	"ICMPUDPTCP"
	/* Traffic class */
	"BULKBECS0CS1"
	/* Less frequent message types */
	"pcap_readypcap_statuspcap_configpcap_triggersample_period"
	"netem_paramsdev_selectiface_list"
	"\"rate\":"
	/* Video telemetry fields (less common - only video flows) */
	"\"video_codec_source\":"
	"\"video_bitrate_kbps\":"
	"\"video_gop_frames\":"
	"\"video_keyframes\":"
	"\"video_frames\":"
	"\"video_fps_x100\":"
	"\"video_profile\":"
	"\"video_level\":"
	"\"video_width\":"
	"\"video_height\":"
	"\"video_jitter_hist\":["
	"\"video_jitter_us\":"
	"\"video_seq_loss\":"
	"\"video_cc_errors\":"
	"\"video_codec\":"
	"\"video_ssrc\":"
	"\"video_type\":"
	/* Audio telemetry fields (less common - only audio flows) */
	"\"audio_bitrate_kbps\":"
	"\"audio_sample_rate\":"
	"\"audio_jitter_us\":"
	"\"audio_seq_loss\":"
	"\"audio_codec\":"
	"\"audio_ssrc\":"
	"\"audio_type\":"
	/* TCP congestion/window fields */
	"\"recent_events\":"
	"\"retransmit_cnt\":"
	"\"zero_window_cnt\":"
	"\"dup_ack_cnt\":"
	"\"ece_cnt\":"
	"\"window_scale\":"
	"\"rwnd_bytes\":"
	"\"saw_syn\":"
	"\"tcp_state\":"
	"\"rtt_us\":"
	/* TCP health indicator fields */
	"\"health_rtt_hist\":["
	"\"health_rtt_samples\":"
	"\"health_status\":"
	"\"health_flags\":"
	/* IPG histogram fields (medium frequency) */
	"\"ipg_hist\":["
	"\"ipg_samples\":"
	"\"ipg_mean_us\":"
	/* Frame size histogram fields (all flows) */
	"\"frame_size_hist\":["
	"\"frame_size_samples\":"
	"\"frame_size_variance\":"
	"\"frame_size_mean\":"
	"\"frame_size_min\":"
	"\"frame_size_max\":"
	/* PPS histogram fields (all flows) */
	"\"pps_hist\":["
	"\"pps_samples\":"
	"\"pps_variance\":"
	"\"pps_mean\":"
	/* Address fields */
	"\"tclass\":\""
	"\"proto\":\""
	"\"dport\":"
	"\"sport\":"
	"\"dst\":\""
	"\"src\":\""
	/* Stats message fields */
	"\"mean_tx_packet_gap\":"
	"\"mean_rx_packet_gap\":"
	"\"max_tx_packet_gap\":"
	"\"max_rx_packet_gap\":"
	"\"min_tx_packet_gap\":"
	"\"min_rx_packet_gap\":"
	"\"sd_whoosh\":"
	"\"max_whoosh\":"
	"\"mean_whoosh\":"
	"\"mean_tx_packets\":"
	"\"mean_rx_packets\":"
	"\"mean_tx_bytes\":"
	"\"mean_rx_bytes\":"
	"\"interval_ns\":"
	/* Toptalk aggregate fields */
	"\"tpackets\":"
	"\"tbytes\":"
	"\"tflows\":"
	/* Most common field names */
	"\"packets\":"
	"\"bytes\":"
	"\"flows\":["
	/* Common histogram patterns (zeros are very frequent) */
	",0,0,0,0"
	"[0,0,0,0"
	/* Most common JSON structure */
	"\"iface\":\""
	"\",\"p\":{"
	"\"msg\":\""
	/* Most frequent message types (at the very end for priority) */
	"toptalk"
	"stats"
	"}}";

const size_t jt_ws_dictionary_len = sizeof(jt_ws_dictionary) - 1;

/* Raw deflate: no zlib header or trailer */
#define WINDOW_BITS -15

int jt_ws_compress(const char *msg, size_t len, unsigned char **out,
                   size_t *out_len)
{
	z_stream strm = { 0 };
	size_t cap = compressBound(len) + 32;
	unsigned char *buf;
	int ret;

	if (len <= JT_WS_COMPRESS_MIN || len > JT_WS_COMPRESS_MAX)
		return 1;
	buf = malloc(1 + cap);
	if (!buf)
		return -1;
	if (deflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, WINDOW_BITS,
	                 8, Z_DEFAULT_STRATEGY) != Z_OK) {
		free(buf);
		return -1;
	}
	buf[0] = JT_WS_COMPRESS_HEADER;
	strm.next_in = (Bytef *)msg;
	strm.avail_in = len;
	strm.next_out = buf + 1;
	strm.avail_out = cap;
	ret = deflateSetDictionary(&strm, (const Bytef *)jt_ws_dictionary,
	                           jt_ws_dictionary_len);
	if (ret == Z_OK)
		ret = deflate(&strm, Z_FINISH);
	*out_len = 1 + strm.total_out;
	deflateEnd(&strm);
	if (ret != Z_STREAM_END) {
		free(buf);
		return -1;
	}
	if (*out_len >= len * 9 / 10) {
		free(buf);
		return 1;
	}
	*out = buf;
	return 0;
}

char *jt_ws_decompress(const unsigned char *frame, size_t len)
{
	z_stream strm = { 0 };
	char *msg;
	int ret;

	if (len < 1 || frame[0] != JT_WS_COMPRESS_HEADER)
		return NULL;
	msg = malloc(JT_WS_COMPRESS_MAX + 1);
	if (!msg)
		return NULL;
	if (inflateInit2(&strm, WINDOW_BITS) != Z_OK) {
		free(msg);
		return NULL;
	}
	strm.next_in = (Bytef *)frame + 1;
	strm.avail_in = len - 1;
	strm.next_out = (Bytef *)msg;
	strm.avail_out = JT_WS_COMPRESS_MAX;
	ret = inflateSetDictionary(&strm, (const Bytef *)jt_ws_dictionary,
	                           jt_ws_dictionary_len);
	if (ret == Z_OK)
		ret = inflate(&strm, Z_FINISH);
	/* All of it, and nothing after it */
	if (ret != Z_STREAM_END || strm.avail_in) {
		inflateEnd(&strm);
		free(msg);
		return NULL;
	}
	msg[strm.total_out] = '\0';
	inflateEnd(&strm);
	return msg;
}
