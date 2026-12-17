#include "rtp.h"

#include <string.h>

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static uint16_t get16(const uint8_t *p)
{
	return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t get32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

size_t rtp_header_size(const rtp_header *h)
{
	size_t n = RTP_HEADER_MIN + 4u * (size_t)(h->csrc_count & 0x0F);

	if (h->extension)
		n += 4u + 4u * (size_t)h->ext_words;
	return n;
}

int rtp_write_header(const rtp_header *h, uint8_t *buf, size_t cap)
{
	if (h == NULL || buf == NULL)
		return RTP_ERR_ARG;
	if (h->version != RTP_VERSION || h->csrc_count > RTP_MAX_CSRC ||
	    h->payload_type > 127 || (h->extension && h->ext_words != 0))
		return RTP_ERR_ARG;

	size_t need = rtp_header_size(h);
	if (cap < need)
		return RTP_ERR_NOSPACE;

	buf[0] = (uint8_t)((RTP_VERSION << 6) | ((h->padding & 1u) << 5) |
			   ((h->extension & 1u) << 4) | h->csrc_count);
	buf[1] = (uint8_t)(((h->marker & 1u) << 7) | h->payload_type);
	put16(buf + 2, h->sequence);
	put32(buf + 4, h->timestamp);
	put32(buf + 8, h->ssrc);
	for (unsigned i = 0; i < h->csrc_count; i++)
		put32(buf + 12 + 4 * i, h->csrc[i]);
	if (h->extension) {
		uint8_t *x = buf + 12 + 4 * h->csrc_count;
		put16(x, h->ext_profile);
		put16(x + 2, 0);
	}
	return (int)need;
}

rtp_status rtp_parse(const uint8_t *buf, size_t len, rtp_header *h,
		     const uint8_t **payload, size_t *payload_len)
{
	if (buf == NULL || h == NULL || payload == NULL || payload_len == NULL)
		return RTP_ERR_ARG;
	if (len < RTP_HEADER_MIN)
		return RTP_ERR_SHORT;

	memset(h, 0, sizeof(*h));
	h->version = (uint8_t)(buf[0] >> 6);
	if (h->version != RTP_VERSION)
		return RTP_ERR_VERSION;
	h->padding = (uint8_t)((buf[0] >> 5) & 1u);
	h->extension = (uint8_t)((buf[0] >> 4) & 1u);
	h->csrc_count = (uint8_t)(buf[0] & 0x0Fu);
	h->marker = (uint8_t)(buf[1] >> 7);
	h->payload_type = (uint8_t)(buf[1] & 0x7Fu);
	h->sequence = get16(buf + 2);
	h->timestamp = get32(buf + 4);
	h->ssrc = get32(buf + 8);

	size_t off = RTP_HEADER_MIN;
	if (len - off < 4u * (size_t)h->csrc_count)
		return RTP_ERR_SHORT;
	for (unsigned i = 0; i < h->csrc_count; i++, off += 4)
		h->csrc[i] = get32(buf + off);

	if (h->extension) {
		if (len - off < 4u)
			return RTP_ERR_SHORT;
		h->ext_profile = get16(buf + off);
		h->ext_words = get16(buf + off + 2);
		off += 4;
		if (len - off < 4u * (size_t)h->ext_words)
			return RTP_ERR_SHORT;
		off += 4u * (size_t)h->ext_words;
	}

	size_t body = len - off;
	if (h->padding) {
		/* last octet = number of padding octets, including itself */
		if (body == 0)
			return RTP_ERR_PADDING;
		uint8_t pad = buf[len - 1];
		if (pad == 0 || pad > body)
			return RTP_ERR_PADDING;
		body -= pad;
	}

	*payload = buf + off;
	*payload_len = body;
	return RTP_OK;
}

void rtp_packetizer_init(rtp_packetizer *p, uint8_t payload_type,
			 uint32_t ssrc, uint16_t initial_seq,
			 uint32_t initial_ts)
{
	p->ssrc = ssrc;
	p->next_seq = initial_seq;
	p->next_ts = initial_ts;
	p->payload_type = (uint8_t)(payload_type & 0x7Fu);
	p->first = 1;
}

int rtp_packetize(rtp_packetizer *p, const uint8_t *payload,
		  size_t payload_len, uint32_t samples, uint8_t *out,
		  size_t cap)
{
	if (p == NULL || out == NULL || (payload == NULL && payload_len > 0))
		return RTP_ERR_ARG;

	rtp_header h;
	memset(&h, 0, sizeof(h));
	h.version = RTP_VERSION;
	h.marker = p->first;
	h.payload_type = p->payload_type;
	h.sequence = p->next_seq;
	h.timestamp = p->next_ts;
	h.ssrc = p->ssrc;

	if (cap < RTP_HEADER_MIN || cap - RTP_HEADER_MIN < payload_len)
		return RTP_ERR_NOSPACE;
	int n = rtp_write_header(&h, out, cap);
	if (n < 0)
		return n;
	if (payload_len)
		memcpy(out + n, payload, payload_len);

	p->first = 0;
	p->next_seq = (uint16_t)(p->next_seq + 1u);
	p->next_ts += samples;
	return n + (int)payload_len;
}
