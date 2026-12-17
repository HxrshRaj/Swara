/* rtp.h - RTP fixed header (RFC 3550 section 5.1), packetizer and parser.
 *
 *  0                   1                   2                   3
 *  0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
 * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
 * |V=2|P|X|  CC   |M|     PT      |       sequence number         |
 * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
 * |                           timestamp                           |
 * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
 * |           synchronization source (SSRC) identifier            |
 * +=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+
 * |            contributing source (CSRC) identifiers             |
 * |                             ....                              |
 * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
 *
 * All multi-byte fields are big-endian on the wire. Plain C11, no
 * allocation, every length is checked: the parser is fuzzed.
 */
#ifndef SWARA_RTP_H
#define SWARA_RTP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RTP_VERSION        2
#define RTP_HEADER_MIN     12u
#define RTP_MAX_CSRC       15u

/* Dynamic/static payload types used by swara (RFC 3551 / RFC 7587). */
#define RTP_PT_PCMU        0   /* G.711 mu-law, static */
#define RTP_PT_L16         96  /* raw 16-bit PCM, dynamic */
#define RTP_PT_OPUS        111 /* Opus, dynamic */

typedef struct {
	uint8_t version;      /* must be 2 */
	uint8_t padding;      /* P bit */
	uint8_t extension;    /* X bit */
	uint8_t csrc_count;   /* CC, 0..15 */
	uint8_t marker;       /* M bit */
	uint8_t payload_type; /* PT, 0..127 */
	uint16_t sequence;
	uint32_t timestamp;
	uint32_t ssrc;
	uint32_t csrc[RTP_MAX_CSRC];
	/* filled by rtp_parse when X is set */
	uint16_t ext_profile;
	uint16_t ext_words;   /* extension length in 32-bit words */
} rtp_header;

typedef enum {
	RTP_OK = 0,
	RTP_ERR_ARG = -1,       /* NULL pointer or field out of range */
	RTP_ERR_SHORT = -2,     /* buffer too small for the header it declares */
	RTP_ERR_VERSION = -3,   /* version != 2 */
	RTP_ERR_PADDING = -4,   /* padding count of 0 or larger than the payload */
	RTP_ERR_NOSPACE = -5    /* output buffer too small */
} rtp_status;

/* Header size in bytes for this header (12 + 4*CC, plus the extension when
 * extension is set). */
size_t rtp_header_size(const rtp_header *h);

/* Serialize h into buf. Writes no extension body (ext_words must be 0 when
 * extension is set by the caller; swara never sends extensions). Returns the
 * number of bytes written or a negative rtp_status. */
int rtp_write_header(const rtp_header *h, uint8_t *buf, size_t cap);

/* Parse a packet. On success fills *h and sets *payload and *payload_len to
 * the payload with CSRCs, extension and padding removed. Never reads past
 * buf + len. */
rtp_status rtp_parse(const uint8_t *buf, size_t len, rtp_header *h,
		     const uint8_t **payload, size_t *payload_len);

/* ---- packetizer: one stream, one SSRC ---- */
typedef struct {
	uint32_t ssrc;
	uint16_t next_seq;
	uint32_t next_ts;
	uint8_t payload_type;
	uint8_t first;        /* set marker on the first packet of a talkspurt */
} rtp_packetizer;

void rtp_packetizer_init(rtp_packetizer *p, uint8_t payload_type,
			 uint32_t ssrc, uint16_t initial_seq,
			 uint32_t initial_ts);

/* Build header + payload into out. `samples` is the frame duration in
 * timestamp units (e.g. 960 for 20 ms of Opus at 48 kHz). Sequence number
 * and timestamp advance (wrapping mod 2^16 / 2^32). Returns packet length
 * or a negative rtp_status. */
int rtp_packetize(rtp_packetizer *p, const uint8_t *payload,
		  size_t payload_len, uint32_t samples, uint8_t *out,
		  size_t cap);

/* Signed distance a - b between two sequence numbers, handling wrap
 * (RFC 3550 A.1 style): result is in [-32768, 32767]. */
static inline int16_t rtp_seq_diff(uint16_t a, uint16_t b)
{
	return (int16_t)(uint16_t)(a - b);
}

#ifdef __cplusplus
}
#endif

#endif /* SWARA_RTP_H */
