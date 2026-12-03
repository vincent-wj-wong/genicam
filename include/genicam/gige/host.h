/* GigE Vision 1.2 control, 1.2/2.x images, and 2.2 GenDC reception. */
#ifndef GENICAM_GIGE_HOST_H
#define GENICAM_GIGE_HOST_H

#include <genicam/gige/common.h>
#include <genicam/host.h>

#ifdef __cplusplus
extern "C" {
#endif

struct gc_gige_device_info {
	char address[GC_GIGE_IPV4_SIZE];
	char interface[GC_GIGE_IPV4_SIZE];
	char manufacturer[33];
	char model[33];
	char serial[17];
	uint16_t port;
	uint16_t version_major;
	uint16_t version_minor;
	char device_version[33];
	char user_name[17];
};

enum gc_gige_gendc_mode {
	GC_GIGE_GENDC_OFF,
	GC_GIGE_GENDC_REQUIRE,
	GC_GIGE_GENDC_IF_AVAILABLE,
};

struct gc_gige_options {
	const char *interface;
	const char *address;
	uint16_t port;
	uint16_t packet_size;
	unsigned int timeout_ms;
	int monitor;
	int enable_gendc;	/* enum gc_gige_gendc_mode */
	int exclusive;		/* Request exclusive control. */
	int enable_multipart;	/* Enable Multipart when advertised. */
	int enable_legacy_chunks;
};

/* A NULL address broadcasts on the selected or available interfaces. */
int gc_gige_discover(const struct gc_gige_options *options,
		     struct gc_gige_device_info *devices, size_t capacity,
		     size_t *count);
int gc_gige_open(const struct gc_gige_options *options,
		 struct gc_device **device);

/* Read the device identity before firmware reset. */
int gc_gige_get_mac(struct gc_device *device, uint64_t *mac);
/* A NULL address broadcasts discovery on the selected or available interfaces. */
int gc_gige_open_by_mac(const struct gc_gige_options *options, uint64_t mac,
			struct gc_device **device);

#ifdef __cplusplus
}
#endif

#endif /* GENICAM_GIGE_HOST_H */
