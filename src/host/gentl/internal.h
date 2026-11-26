/* EMVA GenICam GenTL 1.6 Producer ABI. */
#ifndef GC_GENTL_INTERNAL_H
#define GC_GENTL_INTERNAL_H

#include <stdint.h>

/* Use C11 types in place of the header's legacy Windows definitions. */
#define GC_USER_DEFINED_TYPES
typedef uint8_t bool8_t;
#include <GenTL.h>
#include <genicam/gige/host.h>

#include "osal/osal.h"

#define TL_NAME			"genicam-gentl.cti"
#define TL_ID			"GenicamGigE"
#define TL_VENDOR		"Genicam SDK"
#define TL_MODEL		"GigE Vision Producer"
#define TL_VERSION		"0.1.0"
#define TL_STREAM_ID		"0"
#define TL_MAX_INTERFACES	64
#define TL_MAX_DEVICES		128
#define TL_MAX_BUFFERS		1024

enum tl_kind {
	TL_SYSTEM = 1,
	TL_INTERFACE,
	TL_DEVICE,
	TL_REMOTE,
	TL_STREAM,
	TL_BUFFER,
	TL_EVENT,
};

struct tl_system {
	enum tl_kind kind;
	struct osal_mutex *lock;
	struct tl_interface *children;
	size_t count;
	char interfaces[TL_MAX_INTERFACES][GC_GIGE_IPV4_SIZE];
};

struct tl_interface {
	enum tl_kind kind;
	struct tl_system *parent;
	struct tl_interface *next;
	struct tl_device *children;
	size_t count;
	char address[GC_GIGE_IPV4_SIZE];
	struct gc_gige_device_info devices[TL_MAX_DEVICES];
};

struct tl_remote {
	enum tl_kind kind;
	struct tl_device *parent;
};

struct tl_device {
	enum tl_kind kind;
	struct tl_interface *parent;
	struct tl_device *next;
	struct tl_stream *stream;
	struct tl_remote remote;
	struct gc_device *device;
	struct gc_gige_device_info info;
	DEVICE_ACCESS_FLAGS mode;
};

struct tl_stream {
	enum tl_kind kind;
	struct tl_device *parent;
	struct gc_stream *stream;
	struct osal_mutex *lock;
	struct osal_thread *worker;
	struct tl_buffer *buffers;
	struct tl_buffer *last;
	struct tl_event *event;
	size_t announced;
	size_t num_in;
	size_t num_out;
	uint64_t started;
	uint64_t delivered;
	uint64_t underruns;
	uint64_t limit;
	uint64_t fired;
	uint64_t completed;
	uint64_t sequence;
	int running;
	int stopping;
	int closing;
};

GC_ERROR tl_result(GC_ERROR error);
GC_ERROR tl_status(int status);
GC_ERROR tl_info(INFO_DATATYPE *type, void *data, size_t *size,
		   INFO_DATATYPE actual, const void *value, size_t length);
GC_ERROR tl_string(INFO_DATATYPE *type, void *data, size_t *size, const char *value);

#define TL_NUM(tag, c_type, value) \
	tl_info(type, data, size, INFO_DATATYPE_##tag, &(c_type){ (value) }, sizeof(c_type))
#define TL_STR(value) tl_string(type, data, size, (value))

static inline int tl_is(const void *handle, enum tl_kind kind)
{
	return handle && *(const enum tl_kind *)handle == kind;
}

static inline unsigned int tl_timeout(uint64_t timeout)
{
	return timeout > UINT32_MAX ? UINT32_MAX : (unsigned int)timeout;
}

#endif /* GC_GENTL_INTERNAL_H */
