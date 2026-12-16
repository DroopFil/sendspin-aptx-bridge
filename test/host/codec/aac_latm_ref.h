/*
 * Reference LATM writer and parser for the AAC tests (test code only; the
 * firmware leaves the LATM header to the Bluetooth stack).
 *
 * An A2DP AAC media packet carries one AudioMuxElement with the
 * StreamMuxConfig in band (RFC 3016, muxConfigPresent = 1), in the form the
 * pinned ESP-IDF stack writes (btc_a2dp_latm_raw.c): useSameStreamMux 0,
 * audioMuxVersion 1, audioMuxVersionA 0, taraBufferFullness 0xFF, one
 * program and one layer, the AudioSpecificConfig of the configured element
 * with its length as a LatmValue and fill bits to the next octet boundary
 * of the length field, frameLengthType 0, latmBufferFullness 0xC0, no other
 * data, no CRC; then payloadLengthInfo (an octet 0xFF for every full 255
 * octets, then the rest) and the access unit. Written from the field
 * layout of ISO/IEC 14496-3 1.7.3, independently of the stack's code; the
 * test codec.aac_latm_stack compares the two.
 */

#ifndef AAC_LATM_REF_H
#define AAC_LATM_REF_H

#include <stddef.h>
#include <stdint.h>

/* Octets of the header in front of an access unit of au_len octets (AAC LC,
 * two-octet AudioSpecificConfig): 9 + au_len / 255 + 1. */
size_t aac_latm_ref_hdr_len(size_t au_len);

/*
 * Writes the AudioMuxElement for an access unit: object type 2 (AAC LC,
 * which both MPEG-2 and MPEG-4 AAC LC elements map to), sampling frequency
 * index sf_index, channel configuration ch_cfg. Returns the octets written,
 * 0 if out_cap is too small.
 */
size_t aac_latm_ref_write(unsigned sf_index, unsigned ch_cfg, const uint8_t *au, size_t au_len,
                          uint8_t *out, size_t out_cap);

/* Only the header (StreamMuxConfig and payloadLengthInfo). */
size_t aac_latm_ref_write_hdr(unsigned sf_index, unsigned ch_cfg, size_t au_len, uint8_t *out, size_t out_cap);

/*
 * Parses an AudioMuxElement of the form above. Returns 0 and the access
 * unit's position and length, and the ASC fields, or -1 when a field does
 * not have the expected value or the lengths do not add up.
 */
int aac_latm_ref_parse(const uint8_t *in, size_t in_len, unsigned *sf_index, unsigned *ch_cfg,
                       size_t *au_off, size_t *au_len);

/* LOAS AudioSyncStream around an AudioMuxElement (3 octets in front). */
size_t aac_loas_wrap(const uint8_t *elem, size_t elem_len, uint8_t *out, size_t out_cap);

#endif
