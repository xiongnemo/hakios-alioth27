/* Borrow one contiguous, uncompressed file from a specified RAM disk.
 * A missing file or disk never selects another disk or an allocated copy.
 */
#ifndef HAKIOS_IMAGE_H
#define HAKIOS_IMAGE_H

#include <mach/mach_types.h>

const uint8_t *hakios_image_plain_file(int disk, const char *dir, const char *name, uint64_t *size);

#endif /* HAKIOS_IMAGE_H */
