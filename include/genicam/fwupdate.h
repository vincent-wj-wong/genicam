/* GenICam FWUpdate 1.0.1 Host API. */
#ifndef GENICAM_FWUPDATE_H
#define GENICAM_FWUPDATE_H

#include <genicam/host.h>

#ifdef __cplusplus
extern "C" {
#endif

struct gc_fwupdate;

struct gc_fwupdate_trust {
	void *context;
	/*
	 * Verify the detached CAdES signature of the exact package.zip bytes.
	 * Return GC_OK only if the signature and signer are trusted.
	 */
	int (*verify)(void *context, const void *package, size_t package_size,
		      const void *signature, size_t signature_size);
	int require_signature;
};

struct gc_fwupdate_options {
	void *context;
	/* Open the same device by transport identity within the supplied timeout. */
	int (*rediscover)(void *context, unsigned int timeout_ms, struct gc_device **device);
	unsigned int rediscover_timeout_ms;
};

struct gc_fwupdate_result {
	size_t completed_steps;
	/* Optional assertion message, borrowed from the update package. */
	const char *message;
};

/* The caller may release the GUF bytes after a successful open. */
int gc_fwupdate_open(const void *guf, size_t size, const struct gc_fwupdate_trust *trust,
		      struct gc_fwupdate **update);
void gc_fwupdate_close(struct gc_fwupdate *update);
size_t gc_fwupdate_count(const struct gc_fwupdate *update);
/* Values are borrowed until close. Language may be NULL for the default. */
const char *gc_fwupdate_info(const struct gc_fwupdate *update, size_t index,
			     const char *key, const char *language);
int gc_fwupdate_matches(const struct gc_fwupdate *update, size_t index,
			 struct gc_nodemap *map, int *matches);
/* Close streams and node maps before apply. Reset replaces *device or clears it on failure. */
int gc_fwupdate_apply(const struct gc_fwupdate *update, size_t index,
		      struct gc_device **device, const struct gc_fwupdate_options *options,
		      struct gc_fwupdate_result *result);

#ifdef __cplusplus
}
#endif

#endif /* GENICAM_FWUPDATE_H */
