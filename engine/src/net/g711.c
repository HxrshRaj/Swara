#include "g711.h"

#include <math.h>

uint8_t g711_ulaw_encode(int16_t pcm)
{
	int x = pcm;
	uint8_t sign = 0;

	if (x < 0) {
		sign = 0x80;
		x = -x; /* int, so -(-32768) does not overflow */
	}
	if (x > G711_ULAW_CLIP)
		x = G711_ULAW_CLIP;
	x += G711_ULAW_BIAS; /* now 132..32767 */

	/* exponent = index of the highest set bit above bit 7 */
	int exponent = 7;
	for (int mask = 0x4000; exponent > 0 && !(x & mask); mask >>= 1)
		exponent--;

	int mantissa = (x >> (exponent + 3)) & 0x0F;
	return (uint8_t)~(sign | (exponent << 4) | mantissa);
}

int16_t g711_ulaw_decode(uint8_t code)
{
	code = (uint8_t)~code;
	int exponent = (code >> 4) & 7;
	int mantissa = code & 0x0F;

	/* (implicit leading 1 at bit 7) + mantissa + half a step, shifted
	 * back up by the exponent: the midpoint of the quantization interval */
	int magnitude = (((mantissa << 3) + G711_ULAW_BIAS) << exponent) - G711_ULAW_BIAS;
	return (int16_t)((code & 0x80) ? -magnitude : magnitude);
}

void g711_ulaw_encode_float(const float *in, uint8_t *out, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		float v = in[i];
		if (!(v == v))
			v = 0.0f; /* NaN */
		if (v > 1.0f)
			v = 1.0f;
		if (v < -1.0f)
			v = -1.0f;
		out[i] = g711_ulaw_encode((int16_t)lrintf(v * 32767.0f));
	}
}

void g711_ulaw_decode_float(const uint8_t *in, float *out, size_t n)
{
	for (size_t i = 0; i < n; i++)
		out[i] = (float)g711_ulaw_decode(in[i]) / 32768.0f;
}
