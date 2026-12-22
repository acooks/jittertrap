#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <jansson.h>

#include "jt_message_types.h"
#include "jt_messages.h"
#include "jt_msg_mcast.h"

static const char *jt_mcast_test_msg =
    "{\"msg\":\"mcast\",\"p\":{\"capturing\":true,"
    "\"time_ms\":86400000,\"since_ms\":80000000,\"total_groups\":3,"
    "\"incomplete\":true,\"no_querier\":false,\"several_queriers\":true,"
    "\"rare_gap_s\":300,\"lifetime_s\":260,\"queriers\":[{\"addr\":\"10.0.0.1\",\"version\":3,"
    "\"in_charge\":true,\"interval_s\":125,\"seen_gap_s\":124}],"
    "\"groups\":["
    "{\"addr\":\"232.1.1.1\",\"total_members\":1,\"total_senders\":0,"
    "\"overdue\":0,\"ran_out_s\":0,\"packets\":0,\"bytes\":0,"
    "\"members\":[{\"addr\":\"10.0.0.2\",\"version\":3,\"exclude\":false,"
    "\"presumed\":false,\"overdue\":false,\"left_s\":250,\"more_sources\":true,"
    "\"sources\":[\"10.1.1.1\",\"10.1.1.2\"]}],\"senders\":[]},"
    "{\"addr\":\"239.1.1.1\",\"total_members\":9,\"total_senders\":1,"
    "\"overdue\":1,\"ran_out_s\":0,\"packets\":5100000000,\"bytes\":6600000000000,"
    "\"members\":[{\"addr\":\"10.0.0.3\",\"version\":2,\"exclude\":true,"
    "\"presumed\":true,\"overdue\":true,\"left_s\":20,\"more_sources\":false,"
    "\"sources\":[]}],\"senders\":[{\"addr\":\"10.0.0.4\","
    "\"packets\":5000000000,\"bytes\":6500000000000,\"idle_s\":0,"
    "\"unwanted\":false}]}]}}";

const char *jt_mcast_test_msg_get(void) { return jt_mcast_test_msg; }

int jt_mcast_free(void *data)
{
	free(data);
	return 0;
}

int jt_mcast_printer(void *data, char *out, int len)
{
	const struct jt_msg_mcast *m = data;
	const char *querier = "none";

	for (int i = 0; i < m->num_queriers; i++) {
		if (m->queriers[i].in_charge)
			querier = m->queriers[i].addr;
	}
	if (m->capturing)
		snprintf(out, len, "Multicast: %d groups, querier: %s\n",
		         m->total_groups, querier);
	else
		snprintf(out, len, "Multicast: not capturing\n");
	return 0;
}

/* These return 0 if the field is there and as it should be */
static int get_int(json_t *obj, const char *key, int *out)
{
	json_int_t v;

	if (jt_msg_get_uint(obj, key, INT_MAX, &v))
		return -1;
	*out = (int)v;
	return 0;
}

static int get_int64(json_t *obj, const char *key, int64_t *out)
{
	json_int_t v;

	if (jt_msg_get_uint(obj, key, INT64_MAX, &v))
		return -1;
	*out = v;
	return 0;
}

static int get_bool(json_t *obj, const char *key, int *out)
{
	json_t *v = json_object_get(obj, key);

	*out = json_is_true(v);
	return json_is_boolean(v) ? 0 : -1;
}

static int get_addr(json_t *v, char out[INET_ADDRSTRLEN])
{
	if (!json_is_string(v))
		return -1;
	snprintf(out, INET_ADDRSTRLEN, "%s", json_string_value(v));
	return 0;
}

static int unpack_querier(json_t *j, struct jt_mcast_querier *q)
{
	return get_addr(json_object_get(j, "addr"), q->addr) ||
	       get_int(j, "version", &q->version) ||
	       get_bool(j, "in_charge", &q->in_charge) ||
	       get_int(j, "interval_s", &q->interval_s) ||
	       get_int(j, "seen_gap_s", &q->seen_gap_s);
}

static int unpack_member(json_t *j, struct jt_mcast_member *m)
{
	json_t *sources = json_object_get(j, "sources");
	json_t *source;
	size_t i;

	if (get_addr(json_object_get(j, "addr"), m->addr) ||
	    get_int(j, "version", &m->version) ||
	    get_bool(j, "exclude", &m->exclude) ||
	    get_bool(j, "presumed", &m->presumed) ||
	    get_bool(j, "overdue", &m->overdue) ||
	    get_int(j, "left_s", &m->left_s) ||
	    get_bool(j, "more_sources", &m->more_sources) ||
	    !json_is_array(sources))
		return -1;
	json_array_foreach(sources, i, source) {
		if (i == JT_MCAST_MAX_SOURCES) {
			m->more_sources = 1;
			break;
		}
		if (get_addr(source, m->sources[i]))
			return -1;
		m->num_sources++;
	}
	return 0;
}

static int unpack_sender(json_t *j, struct jt_mcast_sender *s)
{
	return get_addr(json_object_get(j, "addr"), s->addr) ||
	       get_int64(j, "packets", &s->packets) ||
	       get_int64(j, "bytes", &s->bytes) ||
	       get_int(j, "idle_s", &s->idle_s) ||
	       get_bool(j, "unwanted", &s->unwanted);
}

/* Like the server, leaves out what there is no room for */
static int unpack_group(json_t *j, struct jt_msg_mcast *m)
{
	struct jt_mcast_group *g = &m->groups[m->num_groups];
	json_t *members = json_object_get(j, "members");
	json_t *senders = json_object_get(j, "senders");
	json_t *v;
	size_t i;

	if (get_addr(json_object_get(j, "addr"), g->addr) ||
	    get_int(j, "total_members", &g->total_members) ||
	    get_int(j, "total_senders", &g->total_senders) ||
	    get_int(j, "overdue", &g->overdue) ||
	    get_int(j, "ran_out_s", &g->ran_out_s) ||
	    get_int64(j, "packets", &g->packets) ||
	    get_int64(j, "bytes", &g->bytes) ||
	    !json_is_array(members) || !json_is_array(senders))
		return -1;
	json_array_foreach(members, i, v) {
		if (m->num_members == JT_MCAST_MAX_MEMBERS)
			break;
		if (unpack_member(v, &m->members[m->num_members]))
			return -1;
		m->num_members++;
		g->num_members++;
	}
	json_array_foreach(senders, i, v) {
		if (m->num_senders == JT_MCAST_MAX_SENDERS)
			break;
		if (unpack_sender(v, &m->senders[m->num_senders]))
			return -1;
		m->num_senders++;
		g->num_senders++;
	}
	m->num_groups++;
	return 0;
}

int jt_mcast_unpacker(json_t *root, void **data)
{
	json_t *p = json_object_get(root, "p");
	json_t *queriers = json_object_get(p, "queriers");
	json_t *groups = json_object_get(p, "groups");
	struct jt_msg_mcast *m = calloc(1, sizeof(*m));
	json_t *v;
	size_t i;

	if (!m)
		return -1;
	/* From the other end of a websocket: refuse what is malformed */
	if (get_bool(p, "capturing", &m->capturing) ||
	    get_int64(p, "time_ms", &m->time_ms) ||
	    get_int64(p, "since_ms", &m->since_ms) ||
	    get_int(p, "total_groups", &m->total_groups) ||
	    get_bool(p, "incomplete", &m->incomplete) ||
	    get_bool(p, "no_querier", &m->no_querier) ||
	    get_bool(p, "several_queriers", &m->several_queriers) ||
	    get_int(p, "rare_gap_s", &m->rare_gap_s) ||
	    get_int(p, "lifetime_s", &m->lifetime_s) ||
	    !json_is_array(queriers) || !json_is_array(groups))
		goto unpack_fail;
	json_array_foreach(queriers, i, v) {
		if (i == JT_MCAST_MAX_QUERIERS)
			break;
		if (unpack_querier(v, &m->queriers[i]))
			goto unpack_fail;
		m->num_queriers++;
	}
	json_array_foreach(groups, i, v) {
		if (i == JT_MCAST_MAX_GROUPS)
			break;
		if (unpack_group(v, m))
			goto unpack_fail;
	}
	*data = m;
	return 0;

unpack_fail:
	free(m);
	return -1;
}

static json_t *pack_member(const struct jt_mcast_member *m)
{
	json_t *sources = json_array();

	for (int i = 0; i < m->num_sources; i++)
		json_array_append_new(sources, json_string(m->sources[i]));
	return json_pack("{s:s, s:i, s:b, s:b, s:b, s:i, s:b, s:o}",
	                 "addr", m->addr, "version", m->version,
	                 "exclude", m->exclude, "presumed", m->presumed,
	                 "overdue", m->overdue,
	                 "left_s", m->left_s, "more_sources", m->more_sources,
	                 "sources", sources);
}

static json_t *pack_group(const struct jt_mcast_group *g,
                          const struct jt_mcast_member *members,
                          const struct jt_mcast_sender *senders)
{
	json_t *js = json_array();
	json_t *jm = json_array();

	for (int i = 0; i < g->num_members; i++)
		json_array_append_new(jm, pack_member(&members[i]));
	for (int i = 0; i < g->num_senders; i++)
		json_array_append_new(
		    js, json_pack("{s:s, s:I, s:I, s:i, s:b}",
		                  "addr", senders[i].addr,
		                  "packets", (json_int_t)senders[i].packets,
		                  "bytes", (json_int_t)senders[i].bytes,
		                  "idle_s", senders[i].idle_s,
		                  "unwanted", senders[i].unwanted));
	return json_pack("{s:s, s:i, s:i, s:i, s:i, s:I, s:I, s:o, s:o}",
	                 "addr", g->addr,
	                 "total_members", g->total_members,
	                 "total_senders", g->total_senders,
	                 "overdue", g->overdue, "ran_out_s", g->ran_out_s,
	                 "packets", (json_int_t)g->packets,
	                 "bytes", (json_int_t)g->bytes,
	                 "members", jm, "senders", js);
}

int jt_mcast_packer(void *data, char **out)
{
	const struct jt_msg_mcast *m = data;
	const struct jt_mcast_member *members = m->members;
	const struct jt_mcast_sender *senders = m->senders;
	json_t *queriers = json_array();
	json_t *groups = json_array();
	json_t *msg;

	for (int i = 0; i < m->num_queriers; i++) {
		const struct jt_mcast_querier *q = &m->queriers[i];

		json_array_append_new(
		    queriers, json_pack("{s:s, s:i, s:b, s:i, s:i}",
		                        "addr", q->addr, "version", q->version,
		                        "in_charge", q->in_charge,
		                        "interval_s", q->interval_s,
		                        "seen_gap_s", q->seen_gap_s));
	}
	for (int i = 0; i < m->num_groups; i++) {
		const struct jt_mcast_group *g = &m->groups[i];

		json_array_append_new(groups, pack_group(g, members, senders));
		members += g->num_members;
		senders += g->num_senders;
	}
	msg = json_pack("{s:s, s:{s:b, s:I, s:I, s:i, s:b, s:b, s:b, s:i, s:i,"
	                " s:o, s:o}}",
	                "msg", jt_messages[JT_MSG_MCAST_V1].key, "p",
	                "capturing", m->capturing,
	                "time_ms", (json_int_t)m->time_ms,
	                "since_ms", (json_int_t)m->since_ms,
	                "total_groups", m->total_groups,
	                "incomplete", m->incomplete,
	                "no_querier", m->no_querier,
	                "several_queriers", m->several_queriers,
	                "rare_gap_s", m->rare_gap_s,
	                "lifetime_s", m->lifetime_s,
	                "queriers", queriers, "groups", groups);
	*out = msg ? json_dumps(msg, JSON_COMPACT) : NULL;
	json_decref(msg);
	return *out ? 0 : -1;
}
