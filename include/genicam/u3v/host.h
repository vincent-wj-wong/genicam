/* USB3 Vision control and single-image acquisition. */
#ifndef GENICAM_U3V_HOST_H
#define GENICAM_U3V_HOST_H

#include <genicam/host.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GC_U3V_ID_SIZE 128
#define GC_U3V_NAME_SIZE 64

struct gc_u3v_device_info {
	char id[GC_U3V_ID_SIZE];
	char manufacturer[GC_U3V_NAME_SIZE];
	char model[GC_U3V_NAME_SIZE];
	char serial[GC_U3V_NAME_SIZE];
	char guid[GC_U3V_NAME_SIZE];
	uint16_t vendor_id;
	uint16_t product_id;
	unsigned int speed_mbps;
};

/* Returns the number of device records written. */
int gc_u3v_discover(struct gc_u3v_device_info *devices, size_t capacity, size_t *count);
/* A NULL id opens the first matching camera. */
int gc_u3v_open(const char *id, struct gc_device **device);

#ifdef __cplusplus
}
#endif

#endif /* GENICAM_U3V_HOST_H */
