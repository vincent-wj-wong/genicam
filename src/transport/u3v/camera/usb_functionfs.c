/* Linux FunctionFS implementation of USB3 Vision bulk endpoints. */
#include "usb.h"

#include "osal/osal.h"
#include "transport/u3v/wire/u3vcp.h"
#include "transport/u3v/wire/usb.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/aio_abi.h>
#include <linux/usb/functionfs.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

struct u3v_usb_gadget {
	int fd[4];
	int input_ready;
	int wake;
	aio_context_t input;
	aio_context_t output;
	struct iocb request;
	uint8_t bytes[U3V_CONTROL_MAX];
	size_t packet_size;
	size_t used;
	size_t expected;
	size_t requested;
	int pending;
	int discard_input;
	int enabled;
};

static size_t descriptors(uint8_t *bytes, unsigned int speed)
{
	const uint16_t packets[] = { 64, 512, 1024 };
	const uint8_t iad[] = { 8, 11, 0, 2, U3V_CLASS, U3V_SUBCLASS, U3V_CONTROL, 0 };
	const uint8_t control[] = { 9, 4, 0, 0, 2, U3V_CLASS, U3V_SUBCLASS, U3V_CONTROL, 0 };
	const uint8_t stream[] = { 9, 4, 1, 0, 1, U3V_CLASS, U3V_SUBCLASS, U3V_STREAM, 0 };
	const uint8_t addrs[] = { 1, 0x81, 0x82 };
	size_t offset = 0;
	size_t i;

	memcpy(bytes, iad, sizeof(iad));
	offset += sizeof(iad);
	memcpy(bytes + offset, control, sizeof(control));
	offset += sizeof(control);
	for (i = 0; i < ARRAY_SIZE(addrs); i++) {
		if (i == 2) {
			memcpy(bytes + offset, stream, sizeof(stream));
			offset += sizeof(stream);
		}
		bytes[offset] = 7;
		bytes[offset + 1] = 5;
		bytes[offset + 2] = addrs[i];
		bytes[offset + 3] = 2;
		gc_put_le16(bytes + offset + 4, packets[speed]);
		bytes[offset + 6] = 0;
		offset += 7;
		if (speed == 2) {
			memset(bytes + offset, 0, 6);
			bytes[offset] = 6;
			bytes[offset + 1] = 0x30;
			offset += 6;
		}
	}
	return offset;
}

static int initialize(int fd)
{
	uint8_t bytes[256] = { 0 };
	uint8_t strings[16] = { 0 };
	size_t size = 24;
	unsigned int i;

	gc_put_le32(bytes, FUNCTIONFS_DESCRIPTORS_MAGIC_V2);
	gc_put_le32(bytes + 8, FUNCTIONFS_HAS_FS_DESC | FUNCTIONFS_HAS_HS_DESC |
			      FUNCTIONFS_HAS_SS_DESC);
	for (i = 0; i < 3; i++) {
		gc_put_le32(bytes + 12 + i * 4, i == 2 ? 9 : 6);
		size += descriptors(bytes + size, i);
	}
	gc_put_le32(bytes + 4, (uint32_t)size);
	gc_put_le32(strings, FUNCTIONFS_STRINGS_MAGIC);
	gc_put_le32(strings + 4, sizeof(strings));
	if (write(fd, bytes, size) != (ssize_t)size ||
	    write(fd, strings, sizeof(strings)) != sizeof(strings))
		return GC_IO;
	return GC_OK;
}

void u3v_usb_gadget_close(struct u3v_usb_gadget *link)
{
	size_t i;

	if (!link)
		return;
	if (link->input)
		syscall(SYS_io_destroy, link->input);
	if (link->output)
		syscall(SYS_io_destroy, link->output);
	if (link->wake >= 0)
		close(link->wake);
	if (link->input_ready >= 0)
		close(link->input_ready);
	for (i = ARRAY_SIZE(link->fd); i > 0; i--) {
		if (link->fd[i - 1] >= 0)
			close(link->fd[i - 1]);
	}
	free(link);
}

int u3v_usb_gadget_open(const char *path, struct u3v_usb_gadget **out)
{
	struct u3v_usb_gadget *link;
	char file[1024];
	size_t i;
	int rc = GC_IO;

	link = calloc(1, sizeof(*link));
	if (!link)
		return GC_NOMEM;
	for (i = 0; i < ARRAY_SIZE(link->fd); i++)
		link->fd[i] = -1;
	link->input_ready = -1;
	link->wake = -1;
	for (i = 0; i < ARRAY_SIZE(link->fd); i++) {
		if (snprintf(file, sizeof(file), "%s/ep%u", path, (unsigned int)i) >=
		    (int)sizeof(file)) {
			rc = GC_INVALID;
			goto fail;
		}
		link->fd[i] = open(file, O_RDWR | O_CLOEXEC | O_NONBLOCK);
		if (link->fd[i] < 0) {
			rc = errno == EACCES ? GC_ACCESS : errno == ENOENT ? GC_NOT_FOUND : GC_IO;
			goto fail;
		}
		if (!i && initialize(link->fd[0]))
			goto fail;
	}
	link->input_ready = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	link->wake = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	if (link->input_ready < 0 || link->wake < 0)
		goto fail;
	if (syscall(SYS_io_setup, 1U, &link->input) ||
	    syscall(SYS_io_setup, 1U, &link->output))
		goto fail;
	*out = link;
	return GC_OK;
fail:
	u3v_usb_gadget_close(link);
	return rc;
}

static int submit(aio_context_t context, struct iocb *request)
{
	struct iocb *entries[] = { request };

	if (syscall(SYS_io_submit, context, 1L, entries) == 1)
		return GC_OK;
	if (errno == ESHUTDOWN || errno == ENODEV || errno == ECONNRESET)
		return GC_STOPPED;
	return errno == EAGAIN || errno == EINTR ? GC_TIMEOUT : GC_IO;
}

static int complete(aio_context_t context, struct io_event *event, unsigned int timeout)
{
	struct timespec ts = { timeout / 1000, (long)(timeout % 1000) * 1000000 };
	long rc;

	do {
		rc = syscall(SYS_io_getevents, context, 1L, 1L, event, &ts);
	} while (!timeout && rc < 0 && errno == EINTR);
	if (rc == 1)
		return GC_OK;
	return !rc || (rc < 0 && errno == EINTR) ? GC_TIMEOUT : GC_IO;
}

static int completion_status(const struct io_event *event)
{
	switch (event->res) {
	case -EINTR:
	case -EAGAIN:
		return GC_TIMEOUT;
	case -ESHUTDOWN:
	case -ENODEV:
	case -ECONNRESET:
		return GC_STOPPED;
	default:
		return event->res < 0 ? GC_IO : GC_OK;
	}
}

static int events(struct u3v_usb_gadget *link, int *disabled)
{
	struct usb_functionfs_event event[8];
	struct usb_endpoint_descriptor endpoint;
	int fd = link->fd[0];
	ssize_t size;
	size_t i;
	int rc;

	size = read(fd, event, sizeof(event));
	if (size < 0)
		return errno == EAGAIN || errno == EINTR ? GC_TIMEOUT : GC_IO;
	for (i = 0; i < (size_t)size / sizeof(*event); i++) {
		switch (event[i].type) {
		case FUNCTIONFS_ENABLE:
			if (ioctl(link->fd[1], FUNCTIONFS_ENDPOINT_DESC, &endpoint))
				return GC_IO;
			link->packet_size = gc_le16((const uint8_t *)&endpoint.wMaxPacketSize);
			if (!link->packet_size || link->packet_size > 1024 ||
			    (link->packet_size & (link->packet_size - 1)))
				return GC_PROTOCOL;
			link->used = 0;
			link->expected = 0;
			link->enabled = 1;
			break;
		case FUNCTIONFS_DISABLE:
		case FUNCTIONFS_UNBIND:
			link->enabled = 0;
			link->discard_input = link->pending;
			link->used = 0;
			link->expected = 0;
			*disabled = 1;
			break;
		case FUNCTIONFS_SETUP:
			rc = event[i].u.setup.bRequestType & USB_DIR_IN ?
			     read(fd, NULL, 0) : write(fd, NULL, 0);
			if (rc < 0 && errno != EL2HLT && errno != EIDRM && errno != EINTR)
				return GC_IO;
			break;
		default:
			break;
		}
	}
	return GC_OK;
}

static int arm_input(struct u3v_usb_gadget *link)
{
	int rc;

	link->requested = link->packet_size;
	if (link->used)
		link->requested = (link->expected - link->used + link->packet_size - 1) &
				  ~(link->packet_size - 1);
	link->request = (struct iocb){
		.aio_lio_opcode = IOCB_CMD_PREAD,
		.aio_fildes = (uint32_t)link->fd[1],
		.aio_buf = (uintptr_t)(link->bytes + link->used),
		.aio_nbytes = link->requested,
		.aio_flags = IOCB_FLAG_RESFD,
		.aio_resfd = (uint32_t)link->input_ready,
	};
	rc = submit(link->input, &link->request);
	if (!rc) {
		link->pending = 1;
		link->discard_input = 0;
	}
	return rc;
}

static int read_input(struct u3v_usb_gadget *link, const void **command, size_t *length)
{
	struct io_event event;
	eventfd_t value;
	size_t received;
	int rc;

	if (eventfd_read(link->input_ready, &value) && errno != EAGAIN && errno != EINTR)
		return GC_IO;
	rc = complete(link->input, &event, 0);
	if (rc)
		return rc;
	link->pending = 0;
	rc = completion_status(&event);
	if (rc || !link->enabled || link->discard_input) {
		link->used = 0;
		link->expected = 0;
		return rc ? rc : GC_TIMEOUT;
	}
	received = (size_t)event.res;
	if (received > link->requested)
		return GC_IO;
	link->used += received;
	if (!link->expected && link->used >= U3V_HEADER_SIZE &&
	    gc_le32(link->bytes) == U3V_CONTROL_MAGIC)
		link->expected = U3V_HEADER_SIZE + gc_le16(link->bytes + 8);
	if (link->expected && link->used == link->expected) {
		*command = link->bytes;
		*length = link->used;
		link->used = 0;
		link->expected = 0;
		return GC_OK;
	}
	if (link->used > link->expected || link->expected > sizeof(link->bytes) ||
	    received < link->requested) {
		link->used = 0;
		link->expected = 0;
	}
	return GC_TIMEOUT;
}

void u3v_usb_gadget_wake(struct u3v_usb_gadget *link)
{
	while (eventfd_write(link->wake, 1) && errno == EINTR)
		;
}

int u3v_usb_gadget_receive(struct u3v_usb_gadget *link, const void **command, size_t *length,
			   unsigned int timeout, int *disabled)
{
	struct pollfd fds[] = {
		{ .fd = link->fd[0], .events = POLLIN },
		{ .fd = link->input_ready, .events = POLLIN },
		{ .fd = link->wake, .events = POLLIN },
	};
	uint64_t deadline = timeout ? osal_deadline(timeout) : 0;
	eventfd_t value;
	int wake;
	int rc;

	*disabled = 0;
	do {
		if (link->enabled && !link->pending) {
			rc = arm_input(link);
			if (rc == GC_STOPPED) {
				link->enabled = 0;
				*disabled = 1;
			} else if (rc) {
				return rc;
			}
		}
		rc = poll(fds, ARRAY_SIZE(fds), timeout > INT_MAX ? INT_MAX : (int)timeout);
		if (rc <= 0)
			return rc < 0 && errno != EINTR ? GC_IO : GC_TIMEOUT;
		if ((fds[0].revents | fds[1].revents | fds[2].revents) &
		    (POLLERR | POLLHUP | POLLNVAL))
			return GC_IO;
		if (fds[0].revents & POLLIN) {
			rc = events(link, disabled);
			if (rc && rc != GC_TIMEOUT)
				return rc;
		}
		wake = fds[2].revents & POLLIN;
		if (wake && eventfd_read(link->wake, &value) && errno != EAGAIN && errno != EINTR)
			return GC_IO;
		if (fds[1].revents & POLLIN) {
			rc = read_input(link, command, length);
			if (rc == GC_STOPPED)
				*disabled = 1;
			else if (rc != GC_TIMEOUT)
				return rc;
		}
		if (wake || *disabled || !deadline)
			break;
		timeout = osal_remaining_ms(deadline);
	} while (timeout);
	return GC_TIMEOUT;
}

static int send_output(struct u3v_usb_gadget *link, struct iocb *request, size_t length,
		       unsigned int timeout)
{
	struct io_event event;
	int rc;

	if (!link->enabled)
		return GC_STOPPED;
	rc = submit(link->output, request);
	if (rc)
		return rc;
	rc = complete(link->output, &event, timeout);
	if (rc) {
		/* Drain or cancel before the caller can release the transfer buffer. */
		syscall(SYS_io_cancel, link->output, request, &event);
		syscall(SYS_io_destroy, link->output);
		link->output = 0;
		if (syscall(SYS_io_setup, 1U, &link->output))
			return GC_IO;
		return rc;
	}
	rc = completion_status(&event);
	return rc ? rc : (size_t)event.res == length ? GC_OK : GC_IO;
}

int u3v_usb_gadget_send(struct u3v_usb_gadget *link, int image, const void *data, size_t length,
			unsigned int timeout)
{
	struct iocb request = {
		.aio_lio_opcode = IOCB_CMD_PWRITE,
		.aio_fildes = (uint32_t)link->fd[image ? 3 : 2],
		.aio_buf = (uintptr_t)data,
		.aio_nbytes = length,
	};

	return send_output(link, &request, length, timeout);
}

int u3v_usb_gadget_send_padded(struct u3v_usb_gadget *link, const void *data, size_t length,
			       const void *padding, size_t pad_size, unsigned int timeout)
{
	const struct iovec buffers[] = {
		{ .iov_base = (void *)data, .iov_len = length },
		{ .iov_base = (void *)padding, .iov_len = pad_size },
	};
	struct iocb request = {
		.aio_lio_opcode = IOCB_CMD_PWRITEV,
		.aio_fildes = (uint32_t)link->fd[3],
		.aio_buf = (uintptr_t)buffers,
		.aio_nbytes = ARRAY_SIZE(buffers),
	};

	if (!length)
		return u3v_usb_gadget_send(link, 1, padding, pad_size, timeout);
	return send_output(link, &request, length + pad_size, timeout);
}
