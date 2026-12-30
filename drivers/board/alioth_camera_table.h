/*
 * Validate the entire IMX582 RWCTAB02 before exposing its typed pointers.
 * See components/camera/tools/alioth_imx582.py. This checks structure,
 * stream controls and mode consistency, not the provenance of the firmware.
 */
#ifndef HAKIOS_ALIOTH_CAMERA_TABLE_H
#define HAKIOS_ALIOTH_CAMERA_TABLE_H

#include "alioth_camera_id.h"

static inline bool
alioth_imx582_table_valid(const void *bytes, uint64_t length)
{
	const uint8_t *base = (const uint8_t *)bytes;
	/* The reader casts the result to structures of 32-bit words. */
	if (((uintptr_t)base & 3u) || length > (4u << 20) || !alioth_imx582_prefix(base, (size_t)length)) {
		return false;
	}
	uint32_t modes = alioth_cam_u32(base + 36);
	/* Skip the power blocks already checked by alioth_imx582_prefix. */
	uint32_t off = 40 + modes * 48 + 12 * (2 + 7 + 6);
	if (off + 4 > length) {
		return false;
	}
	uint32_t blocks = alioth_cam_u32(base + off);
	off += 4;
	if (blocks != modes + 5 && blocks != modes + 6) {
		return false;
	}
	static const char suffix[][8] = { "init", "on", "off", "holdon", "holdoff", "tpgon" };
	for (uint32_t i = 0; i < blocks; i++) {
		if (length - off < 12) {
			return false;
		}
		char res[8] = { 'r', 'e', 's', (char)('0' + i) };
		if (i >= 10) {
			res[3] = '1';
			res[4] = (char)('0' + i - 10);
		}
		if (memcmp(base + off, i < modes ? res : suffix[i - modes], 8)) {
			return false;
		}
		uint32_t n = alioth_cam_u32(base + off + 8);
		off += 12;
		if (!n || n > 8192 || n > (length - off) / 12) {
			return false;
		}
		/* For Sony RAW10 the final programmed geometry must agree with
		 * the DMA request. Also reject missing byte writes. */
		uint32_t seen = 0;
		uint8_t geometry[8] = { 0 };
		uint32_t waits = 0;
		for (uint32_t j = 0; j < n; j++, off += 12) {
			const uint8_t *p = base + off;
			uint32_t address = p[0] | (uint32_t)p[1] << 8;
			uint32_t delay = alioth_cam_u32(p + 8);
			if (p[3] || alioth_cam_u32(p + 4) != 0x102 || delay > 100000 || (waits += delay) > 1000000) {
				return false;
			}
			if (i > modes && i <= modes + 4) {
				/* Stream and grouped parameter hold are separate commands. */
				uint32_t cmd = i - modes;
				if (n != 1 || address != (cmd < 3 ? 0x0100u : 0x0104u) || p[2] != (cmd & 1)) {
					return false;
				}
			} else if (address == 0x0100 || address == 0x0104) {
				return false;
			}
			if (i >= modes) {
				continue;
			}
			if (address >= 0x0112 && address <= 0x0114) {
				if (p[2] != (address == 0x0114 ? 3 : 10)) {
					return false;
				}
				seen |= 1u << (8 + address - 0x0112);
			} else if ((address >= 0x0340 && address <= 0x0343) || (address >= 0x034c && address <= 0x034f)) {
				unsigned byte = address < 0x034c ? address - 0x0340 : address - 0x034c + 4;
				geometry[byte] = p[2];
				seen |= 1u << byte;
			}
		}
		if (i < modes) {
			const uint8_t *m = base + 40 + i * 48;
			uint32_t w = alioth_cam_u32(m), h = alioth_cam_u32(m + 4);
			uint32_t frame = alioth_cam_u32(m + 36), fps = alioth_cam_u32(m + 40);
			if (seen != 0x7ff || !w || (w & 3) || w > 8192 || !h || (h & 1) || h > 8192 ||
			    alioth_cam_u32(m + 8) > 8192 || alioth_cam_u32(m + 12) > 8192 ||
			    alioth_cam_u32(m + 24) > 255 || !alioth_cam_u32(m + 28) || !alioth_cam_u32(m + 32) ||
			    frame <= 40 || frame > 0xfff0 || !fps || fps > 500000 || alioth_cam_u32(m + 44) != 0x2b) {
				return false;
			}
			const uint32_t fields[] = { frame, alioth_cam_u32(m + 32), w, h };
			for (unsigned k = 0; k < 4; k++) {
				if (fields[k] != ((uint32_t)geometry[2 * k] << 8 | geometry[2 * k + 1])) {
					return false;
				}
			}
		}
	}
	return off == length;
}
#endif
