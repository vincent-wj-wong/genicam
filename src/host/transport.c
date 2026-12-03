#include "transport.h"

extern const struct gc_host_transport gc_gige_transport;

#ifdef GC_BUILD_U3V_HOST
extern const struct gc_host_transport gc_u3v_transport;
#endif

const struct gc_host_transport *const gc_host_transports[] = {
	&gc_gige_transport,
#ifdef GC_BUILD_U3V_HOST
	&gc_u3v_transport,
#endif
	NULL,
};
