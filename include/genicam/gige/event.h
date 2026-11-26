/* GigE Vision 1.x/2.x and 3.0.00 GVCP message channel. */
#ifndef GENICAM_GIGE_EVENT_H
#define GENICAM_GIGE_EVENT_H

#include <genicam/host.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GC_GIGE_EVENT_RECORD_MAX 540

struct gc_gige_event_channel;

struct gc_gige_event {
	uint16_t id;
	uint16_t stream_index;
	uint64_t block_id;
	uint64_t timestamp;
	size_t size;
	size_t data_offset;
	uint8_t record[GC_GIGE_EVENT_RECORD_MAX];
};

/* Open on the controlling device and close before closing that device. */
int gc_gige_event_open(struct gc_device *device, struct gc_gige_event_channel **channel);
/* Serialize receive and close. The record excludes the GVCP header. */
int gc_gige_event_receive(struct gc_gige_event_channel *channel,
			   struct gc_gige_event *event, unsigned int timeout_ms);
void gc_gige_event_close(struct gc_gige_event_channel *channel);

#ifdef __cplusplus
}
#endif

#endif /* GENICAM_GIGE_EVENT_H */
