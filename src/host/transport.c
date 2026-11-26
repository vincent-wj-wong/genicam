#include "transport.h"

extern const struct gc_host_transport gc_gige_transport;

const struct gc_host_transport *const gc_host_transports[] = {
	&gc_gige_transport,
	NULL,
};
