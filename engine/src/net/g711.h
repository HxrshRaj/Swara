/* g711.h - ITU-T G.711 mu-law companding, written from the spec.
 *
 * A 16-bit linear sample is mapped to 8 bits: 1 sign bit, a 3-bit
 * exponent (segment) and a 4-bit mantissa. Segment e covers magnitudes
 * whose biased value (|x| + 132) has its top bit at position e + 7, so
 * the quantization step doubles every segment (8, 16, ... 1024 in 16-bit
 * units): fine steps for quiet samples, coarse ones for loud samples,
 * which keeps the signal-to-quantization-noise ratio roughly constant.
 * The byte is bit-inverted on the wire (so silence is 0xFF).
 */
#ifndef SWARA_G711_H
#define SWARA_G711_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define G711_ULAW_BIAS 0x84   /* 132 */
#define G711_ULAW_CLIP 32635

uint8_t g711_ulaw_encode(int16_t pcm);
int16_t g711_ulaw_decode(uint8_t code);

/* Segment (exponent) a code was encoded in, 0..7. */
static inline int g711_ulaw_segment(uint8_t code)
{
	return (int)((uint8_t)~code >> 4) & 7;
}

/* Buffer helpers; float samples are in [-1, 1] (clipped). */
void g711_ulaw_encode_float(const float *in, uint8_t *out, size_t n);
void g711_ulaw_decode_float(const uint8_t *in, float *out, size_t n);

#ifdef __cplusplus
}
#endif

#endif /* SWARA_G711_H */
