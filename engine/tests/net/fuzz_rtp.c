/* Fuzz target for the RTP depacketizer (rtp_parse).
 *
 * libFuzzer:  clang -fsanitize=fuzzer,address,undefined ... fuzz_rtp.c rtp.c
 * standalone: cc -DFUZZ_STANDALONE ... (random inputs, for gcc / no libFuzzer)
 *
 * Invariants checked on every input:
 *   - rtp_parse never reads outside [data, data+size) (ASan enforces this)
 *   - on success the payload lies inside the buffer and the declared
 *     header + payload + padding add up to exactly `size`
 *   - on success, re-serializing the fixed header + CSRCs reproduces the
 *     input bytes (round trip), when there is no extension
 *   - any input shorter than 12 bytes or with version != 2 is rejected
 */
#include "rtp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "invariant violated at line %d: %s\n", __LINE__, #c); abort(); } } while (0)

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	/* copy into an exact-size heap buffer so ASan catches 1-byte overreads */
	uint8_t *buf = (uint8_t *)malloc(size ? size : 1);
	if (!buf)
		return 0;
	if (size)
		memcpy(buf, data, size);

	rtp_header h;
	const uint8_t *pl = NULL;
	size_t plen = 0;
	rtp_status st = rtp_parse(buf, size, &h, &pl, &plen);

	if (size < RTP_HEADER_MIN || (buf[0] >> 6) != 2)
		CHECK(st != RTP_OK);

	if (st == RTP_OK) {
		CHECK(h.version == 2 && h.csrc_count <= 15 && h.payload_type <= 127);
		CHECK(pl >= buf && pl + plen <= buf + size);
		size_t hdr = rtp_header_size(&h);
		size_t pad = h.padding ? buf[size - 1] : 0;
		CHECK(hdr + plen + pad == size);
		CHECK(pl == buf + hdr);
		if (!h.extension) {
			uint8_t out[RTP_HEADER_MIN + 4 * RTP_MAX_CSRC];
			int n = rtp_write_header(&h, out, sizeof out);
			CHECK(n == (int)hdr);
			CHECK(memcmp(out, buf, (size_t)n) == 0);
		}
	}
	free(buf);
	return 0;
}

#ifdef FUZZ_STANDALONE
/* Random inputs biased towards plausible RTP: version 2 most of the time,
 * random CC/X/P bits and lengths around the header size. */
int main(int argc, char **argv)
{
	unsigned long iters = argc > 1 ? strtoul(argv[1], NULL, 10) : 1000000ul;
	uint64_t s = 0x9E3779B97F4A7C15ull;
	uint8_t buf[256];
	for (unsigned long i = 0; i < iters; i++) {
		s ^= s << 13; s ^= s >> 7; s ^= s << 17;
		size_t len = (size_t)(s % 120);
		for (size_t k = 0; k < len; k++) {
			s ^= s << 13; s ^= s >> 7; s ^= s << 17;
			buf[k] = (uint8_t)s;
		}
		if (len && (s & 3) != 0)
			buf[0] = (uint8_t)((buf[0] & 0x3F) | 0x80);
		LLVMFuzzerTestOneInput(buf, len);
	}
	printf("fuzz_rtp: %lu random inputs, all invariants held\n", iters);
	return 0;
}
#endif
