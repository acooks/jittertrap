#include <string.h>
#include <limits.h>
#include <jansson.h>

#include "jt_message_types.h"
#include "jt_messages.h"

#include "jt_msg_set_netem.h"

static const char *jt_set_netem_test_msg =
    "{\"msg\":\"set_netem\", "
    "\"p\":{\"dev\":\"wlp3s0\",\"delay\":0,\"jitter\":0,\"loss\":0}}";

const char *jt_set_netem_test_msg_get(void) { return jt_set_netem_test_msg; }

int jt_set_netem_free(void *data)
{
	struct jt_msg_netem_params *p = data;
	free(p);
	return 0;
}

int jt_set_netem_printer(void *data, char *out, int len)
{
	struct jt_msg_netem_params *p = data;

	snprintf(out, len, "Impairment params:\n"
	         "\tInterface:  %s\n"
	         "\tDelay:      %dms\n"
	         "\tJitter:  +/-%dms\n"
	         "\tLoss:       %d",
	         p->iface, p->delay, p->jitter, p->loss);
	return 0;
}

int jt_set_netem_packer(void *data, char **out)
{
	struct jt_msg_netem_params *params = data;
	json_t *t = json_object();
	json_t *p = json_object();

	json_object_set_new(p, "dev", json_string(params->iface));
	json_object_set_new(p, "delay", json_integer(params->delay));
	json_object_set_new(p, "jitter", json_integer(params->jitter));
	json_object_set_new(p, "loss", json_integer(params->loss));

	json_object_set_new(
	    t, "msg", json_string(jt_messages[JT_MSG_SET_NETEM_V1].key));
	json_object_set(t, "p", p);
	*out = json_dumps(t, 0);
	json_object_clear(p);
	json_decref(p);
	json_object_clear(t);
	json_decref(t);
	return 0;
}

int jt_set_netem_unpacker(json_t *root, void **data)
{
	json_t *params_token;
	struct jt_msg_netem_params *params;

	/* Client input is untrusted: reject anything malformed, never assert. */
	params_token = json_object_get(root, "p");
	if (!json_is_object(params_token))
		return -1;

	params = malloc(sizeof(struct jt_msg_netem_params));
	if (!params)
		return -1;

	json_t *token = json_object_get(params_token, "dev");
	if (!json_is_string(token))
		goto cleanup_unpack_fail;
	snprintf(params->iface, MAX_IFACE_LEN, "%s", json_string_value(token));

	json_int_t delay, jitter, loss, rate = 0;
	if (jt_msg_get_uint(params_token, "delay", INT_MAX, &delay) ||
	    jt_msg_get_uint(params_token, "jitter", INT_MAX, &jitter) ||
	    jt_msg_get_uint(params_token, "loss", INT_MAX, &loss) ||
	    /* 'rate' is optional: older clients omit it, meaning no limit */
	    jt_msg_get_uint(params_token, "rate", INT_MAX, &rate) < 0)
		goto cleanup_unpack_fail;

	params->delay = delay;
	params->jitter = jitter;
	params->loss = loss;
	params->rate = rate;

	*data = params;
	json_object_clear(params_token);
	return 0;

cleanup_unpack_fail:
	free(params);
	json_object_clear(params_token);
	return -1;
}
