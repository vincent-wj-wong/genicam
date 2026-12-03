/* USB3 Vision 1.x single-image bulk streaming. */
#include "internal.h"
#include "transport/u3v/wire/u3vsp.h"

#include <stdlib.h>
#include <string.h>

struct u3v_stream {
	struct gc_stream stream;
	struct u3v_device *dev;
	struct osal_mutex *lock;
	struct gc_stream_stats stats;
	struct u3v_stream_plan plan;
	uint8_t *scratch;
	uint8_t *discard;
	size_t discard_size;
	size_t payload;
	int running;
	int receiving;
	int broken;
};

static int stream_start(void *context)
{
	struct u3v_stream *stream = context;
	struct gc_device *dev = &stream->dev->device;
	const uint64_t sirm = stream->dev->sirm;
	uint8_t bytes[24];
	struct u3v_stream_plan plan;
	uint32_t shift;
	uint32_t alignment;
	uint32_t limit;
	uint64_t payload;
	size_t capacity;
	void *scratch;
	int rc;

	osal_mutex_lock(stream->lock);
	if (stream->receiving) {
		rc = GC_BUSY;
		goto out;
	}
	if (stream->running) {
		rc = stream->broken ? GC_PROTOCOL : GC_OK;
		goto out;
	}
	rc = gc_device_write_register(dev, sirm + U3V_SIRM_CONTROL, 0);
	if (rc)
		goto out;
	rc = gc_device_read(dev, sirm, bytes, sizeof(bytes));
	if (rc)
		goto out;
	shift = gc_le32(bytes) >> 24;
	payload = gc_le64(bytes + U3V_SIRM_PAYLOAD);
	if (shift >= 32 || (1U << shift) > U3V_TRANSFER_MAX ||
	    !payload || payload > GC_IMAGE_LIMIT ||
	    gc_le32(bytes + U3V_SIRM_LEADER) > U3V_TRANSFER_MAX ||
	    gc_le32(bytes + U3V_SIRM_TRAILER) > U3V_TRANSFER_MAX) {
		rc = GC_UNSUPPORTED;
		goto out;
	}
	alignment = 1U << shift;
	limit = U3V_TRANSFER_MAX;
	plan.leader = gc_le32(bytes + U3V_SIRM_LEADER);
	plan.trailer = gc_le32(bytes + U3V_SIRM_TRAILER);
	if (plan.leader < U3V_LEADER_SIZE)
		plan.leader = U3V_LEADER_SIZE;
	if (plan.trailer < U3V_TRAILER_SIZE)
		plan.trailer = U3V_TRAILER_SIZE;
	plan.leader = (plan.leader + alignment - 1) & ~(alignment - 1);
	plan.trailer = (plan.trailer + alignment - 1) & ~(alignment - 1);
	plan.size = payload < limit ? ((uint32_t)payload + alignment - 1) & ~(alignment - 1) :
					     limit;
	plan.count = (uint32_t)(payload / plan.size);
	plan.final[0] = ((uint32_t)(payload % plan.size) + alignment - 1) & ~(alignment - 1);
	plan.final[1] = 0;
	rc = u3v_check_plan(&plan, (size_t)payload);
	if (rc)
		goto out;
	capacity = plan.leader + plan.trailer;
	if (payload % alignment)
		capacity += plan.final[0];
	scratch = realloc(stream->scratch, capacity);
	if (!scratch) {
		rc = GC_NOMEM;
		goto out;
	}
	stream->scratch = scratch;
	rc = stream->dev->link.reset_stream(stream->dev->link.context);
	if (rc && rc != GC_UNSUPPORTED)
		goto out;
	u3v_write_plan(bytes, &plan);
	rc = gc_device_write(dev, sirm + U3V_SIRM_MAX_LEADER, bytes, sizeof(bytes));
	if (!rc)
		rc = gc_device_write_register(dev, sirm + U3V_SIRM_CONTROL, 1);
	if (!rc) {
		stream->plan = plan;
		stream->payload = (size_t)payload;
		stream->running = 1;
		stream->broken = 0;
	}
out:
	osal_mutex_unlock(stream->lock);
	return rc;
}

static int stream_stop(void *context)
{
	struct u3v_stream *stream = context;
	int rc = GC_OK;

	osal_mutex_lock(stream->lock);
	if (stream->running) {
		stream->running = 0;
		if (stream->dev->link.cancel_image)
			stream->dev->link.cancel_image(stream->dev->link.context);
		rc = gc_device_write_register(&stream->dev->device,
					       stream->dev->sirm + U3V_SIRM_CONTROL, 0);
	}
	osal_mutex_unlock(stream->lock);
	return rc;
}

static int read_batch(struct u3v_link *link, struct u3v_rx *rx, size_t count,
		      uint64_t deadline, int first)
{
	unsigned int timeout = osal_remaining_ms(deadline);

	if (!timeout && !first)
		return GC_TIMEOUT;
	if (link->read_image)
		return link->read_image(link->context, rx, count, timeout);
	return link->bulk(link->context, U3V_IMAGE_IN, rx->data, rx->size,
			  &rx->actual, timeout);
}

static int read_frame(struct u3v_stream *stream, struct gc_frame *frame,
		       uint64_t deadline, int *partial)
{
	const struct u3v_stream_plan *plan = &stream->plan;
	struct u3v_link *link = &stream->dev->link;
	struct u3v_rx rx[U3V_RX_BATCH_MAX];
	uint32_t parts[U3V_RX_BATCH_MAX];
	size_t used[U3V_RX_BATCH_MAX];
	uint8_t *copy[U3V_RX_BATCH_MAX];
	uint32_t trailer = plan->count + 3;
	uint8_t *data = frame->data;
	size_t remaining = stream->payload;
	size_t expected;
	size_t depth;
	size_t size;
	size_t n;
	size_t i;
	uint32_t part = 0;
	uint8_t *discard;
	int small = frame->capacity < remaining;
	int rc;

	if (small && plan->size > stream->discard_size) {
		discard = realloc(stream->discard, plan->size);
		if (!discard)
			return GC_NOMEM;
		stream->discard = discard;
		stream->discard_size = plan->size;
	}
	/* Discarded payload segments share a single scratch buffer. */
	depth = link->read_image && !small ? ARRAY_SIZE(rx) : 1;
	while (part <= trailer) {
		n = 0;
		for (; part <= trailer && n < depth; part++) {
			parts[n] = part;
			copy[n] = NULL;
			used[n] = 0;
			if (!part) {
				rx[n] = (struct u3v_rx){ stream->scratch, plan->leader, 0 };
			} else if (part == trailer) {
				rx[n] = (struct u3v_rx){
					stream->scratch + plan->leader, plan->trailer, 0,
				};
			} else {
				size = part <= plan->count ? plan->size :
				       plan->final[part - plan->count - 1];
				if (!size)
					continue;
				used[n] = size < remaining ? size : remaining;
				rx[n] = (struct u3v_rx){ data, size, 0 };
				if (small) {
					rx[n].data = stream->discard;
				} else {
					if (used[n] != size) {
						copy[n] = data;
						rx[n].data = stream->scratch + plan->leader +
							     plan->trailer;
					}
					data += used[n];
				}
				remaining -= used[n];
			}
			n++;
		}
		rc = read_batch(link, rx, n, deadline, !parts[0]);
		if (rc) {
			for (i = 0; i < n; i++)
				*partial |= rx[i].actual != 0;
			return rc;
		}
		*partial = 1;
		for (i = 0; i < n; i++) {
			if (rx[i].actual > rx[i].size)
				return GC_PROTOCOL;
			if (!parts[i]) {
				rc = u3v_read_leader(rx[i].data, rx[i].actual, frame);
				if (!rc)
					rc = gc_image_layout(frame, &expected);
				if (rc || expected != stream->payload)
					return rc ? rc : GC_PROTOCOL;
			} else if (parts[i] == trailer) {
				rc = u3v_read_trailer(rx[i].data, rx[i].actual, frame->block_id,
						      stream->payload);
				if (rc)
					return rc;
			} else {
				if (rx[i].actual < used[i])
					return GC_PROTOCOL;
				if (copy[i])
					memcpy(copy[i], rx[i].data, used[i]);
			}
		}
	}
	*partial = 0;
	if (small)
		return GC_BUFFER_SMALL;
	frame->size = stream->payload;
	return GC_OK;
}

static int stream_receive(void *context, struct gc_frame *frame, unsigned int timeout)
{
	struct u3v_stream *stream = context;
	int partial = 0;
	int rc;

	osal_mutex_lock(stream->lock);
	if (!stream->running || stream->receiving || stream->broken) {
		rc = !stream->running ? GC_STOPPED : stream->receiving ? GC_BUSY : GC_PROTOCOL;
		osal_mutex_unlock(stream->lock);
		return rc;
	}
	stream->receiving = 1;
	osal_mutex_unlock(stream->lock);
	rc = read_frame(stream, frame, osal_deadline(timeout), &partial);
	osal_mutex_lock(stream->lock);
	stream->receiving = 0;
	stream->broken = partial;
	if (!rc)
		stream->stats.completed++;
	else if (partial || rc == GC_BUFFER_SMALL)
		stream->stats.incomplete++;
	if (rc == GC_PROTOCOL)
		stream->stats.invalid_packets++;
	if (!stream->running)
		rc = GC_STOPPED;
	osal_mutex_unlock(stream->lock);
	return rc;
}

static int stream_stats(void *context, struct gc_stream_stats *stats)
{
	struct u3v_stream *stream = context;

	osal_mutex_lock(stream->lock);
	*stats = stream->stats;
	osal_mutex_unlock(stream->lock);
	return GC_OK;
}

static void stream_close(void *context)
{
	struct u3v_stream *stream = context;

	stream_stop(stream);
	osal_mutex_lock(stream->dev->lock);
	stream->dev->stream_open = 0;
	osal_mutex_unlock(stream->dev->lock);
	osal_mutex_destroy(stream->lock);
	free(stream->discard);
	free(stream->scratch);
	free(stream);
}

static const struct gc_stream_ops ops = {
	.close = stream_close,
	.start = stream_start,
	.stop = stream_stop,
	.receive = stream_receive,
	.stats = stream_stats,
};

int u3v_stream_open(void *context, struct gc_stream **out)
{
	struct u3v_device *dev = context;
	struct u3v_stream *stream;
	int rc = GC_BUSY;

	if (dev->monitor)
		return GC_ACCESS;
	osal_mutex_lock(dev->lock);
	if (!dev->stream_open) {
		dev->stream_open = 1;
		rc = GC_OK;
	}
	osal_mutex_unlock(dev->lock);
	if (rc)
		return rc;
	stream = calloc(1, sizeof(*stream));
	if (stream)
		stream->lock = osal_mutex_create();
	if (!stream || !stream->lock) {
		free(stream);
		osal_mutex_lock(dev->lock);
		dev->stream_open = 0;
		osal_mutex_unlock(dev->lock);
		return GC_NOMEM;
	}
	stream->dev = dev;
	stream->stream = (struct gc_stream){ .ops = &ops, .context = stream };
	*out = &stream->stream;
	return GC_OK;
}
