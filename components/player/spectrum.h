/* Spectrum analysis of the player output (internal) */
#pragma once

#include <stddef.h>
#include <stdint.h>

void spectrum_reset(void);

/* Feed decoded PCM (interleaved, 1 or 2 channels); keeps the most recent samples */
void spectrum_feed(const int16_t *pcm, size_t frames, uint8_t channels);

/* Band levels 0..1 on a logarithmic frequency axis */
void spectrum_compute(float *bands, int band_count, uint32_t sample_rate);
