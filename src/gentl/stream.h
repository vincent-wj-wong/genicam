/* GenICam GenTL 1.6 data stream internals. */
#ifndef GC_GENTL_STREAM_H
#define GC_GENTL_STREAM_H

#include "internal.h"

enum buffer_state {
	BUFFER_IDLE,
	BUFFER_INPUT,
	BUFFER_FILLING,
	BUFFER_OUTPUT,
};

struct tl_segment {
	void *base;
	size_t capacity;
	size_t filled;
};

struct tl_buffer {
	enum tl_kind kind;
	struct tl_buffer *next;
	struct tl_buffer *prev;
	struct tl_buffer *queue_next;
	struct tl_buffer *queue_prev;
	void *memory;
	void *user;
	size_t capacity;
	size_t filled;
	struct gc_frame frame;
	struct gc_frame_part *parts;
	struct tl_segment *virtual_segments;
	size_t parts_capacity;
	size_t segment_count;
	size_t virtual_count;
	size_t virtual_capacity;
	enum buffer_state state;
	int allocated;
	int composite;
	int incomplete;
	int oversized;
	int fresh;
	struct tl_segment segments[];
};

struct tl_event {
	enum tl_kind kind;
	EVENT_TYPE type;
	struct osal_mutex *lock;
	struct osal_cond *ready;
	struct tl_stream *stream;
	struct tl_device *device;
	void *channel;
	struct osal_thread *worker;
	struct tl_event_item *items;
	uint64_t generation;
	uint64_t fired;
	size_t head;
	size_t count;
	GC_ERROR read_error;
	unsigned int waiters;
	unsigned int aborts;
	int registered;
	int retiring;
	int closing;
};

int tl_stream_events_init(struct tl_stream *stream);
void tl_stream_events_destroy(struct tl_stream *stream);
void tl_event_report(struct tl_stream *stream, int status);
GC_ERROR tl_stream_info(struct tl_stream *stream, STREAM_INFO_CMD cmd,
			INFO_DATATYPE *type, void *data, size_t *size);
uint64_t tl_pixel_namespace(uint32_t code);
void tl_buffer_state(struct tl_stream *stream, struct tl_buffer *buffer,
		      enum buffer_state state);
struct tl_buffer *tl_first_buffer(struct tl_stream *stream, enum buffer_state state);
struct tl_buffer *tl_find_buffer(struct tl_stream *stream, BUFFER_HANDLE handle);
void tl_buffer_destroy(struct tl_buffer *buffer);
int tl_buffer_target(struct tl_stream *stream, const struct tl_buffer *buffer,
		      struct gc_frame *frame);
int tl_buffer_complete(struct tl_stream *stream, struct tl_buffer *buffer,
			const struct gc_frame *frame);
GC_ERROR tl_prepare_buffers(struct tl_stream *stream);
GC_ERROR tl_stream_blob_info(const struct tl_stream *stream, enum gc_stream_blob blob,
			       INFO_DATATYPE *type, void *data, size_t *size);
GC_ERROR tl_flow_limits(struct tl_stream *stream, size_t **sizes, size_t *count);

#endif /* GC_GENTL_STREAM_H */
