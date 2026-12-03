/* USB3 Vision 1.x interface descriptor identifiers. */
#ifndef GC_U3V_USB_H
#define GC_U3V_USB_H

#define U3V_CLASS		0xef
#define U3V_SUBCLASS		0x05
#define U3V_DEVICE_INFO		0x24

enum u3v_interface_protocol {
	U3V_CONTROL = 0x00,
	U3V_EVENT = 0x01,
	U3V_STREAM = 0x02,
};

#endif /* GC_U3V_USB_H */
