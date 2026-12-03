/* USB3 Vision 1.x camera gadget backend interface. */
#ifndef GC_U3V_CAMERA_USB_H
#define GC_U3V_CAMERA_USB_H

#include <genicam/status.h>
#include <stddef.h>

struct u3v_usb_gadget;

int u3v_usb_gadget_open(const char *path, struct u3v_usb_gadget **link);
void u3v_usb_gadget_close(struct u3v_usb_gadget *link);
void u3v_usb_gadget_wake(struct u3v_usb_gadget *link);
int u3v_usb_gadget_receive(struct u3v_usb_gadget *link, const void **command, size_t *length,
			   unsigned int timeout, int *disabled);
int u3v_usb_gadget_send(struct u3v_usb_gadget *link, int image, const void *data, size_t length,
			unsigned int timeout);
int u3v_usb_gadget_send_padded(struct u3v_usb_gadget *link, const void *data, size_t length,
			       const void *padding, size_t pad_size, unsigned int timeout);

#endif /* GC_U3V_CAMERA_USB_H */
