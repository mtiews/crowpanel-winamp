#include "spectrum.h"

#include <math.h>
#include <string.h>
#include "freertos/FreeRTOS.h"

#define FFT_N       2048            /* 21.5 Hz bins at 44.1 kHz: the low bands need them */
#define RING_N      2048            /* power of two, >= FFT_N */
#define FREQ_MIN    60.0f
#define FREQ_MAX    16000.0f
#define DB_FLOOR    (-60.0f)

static int16_t s_ring[RING_N];
static uint32_t s_write;            /* total samples written (wraps) */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

/* Only used from the UI task */
static float s_re[FFT_N], s_im[FFT_N], s_window[FFT_N];
static bool s_window_ready;

void spectrum_reset(void)
{
    taskENTER_CRITICAL(&s_lock);
    memset(s_ring, 0, sizeof(s_ring));
    taskEXIT_CRITICAL(&s_lock);
}

void spectrum_feed(const int16_t *pcm, size_t frames, uint8_t channels)
{
    /* Only the last RING_N frames matter */
    if (frames > RING_N) {
        pcm += (frames - RING_N) * channels;
        frames = RING_N;
    }
    taskENTER_CRITICAL(&s_lock);
    for (size_t i = 0; i < frames; i++) {
        int32_t v = pcm[i * channels];
        if (channels > 1) {
            v = (v + pcm[i * channels + 1]) / 2;
        }
        s_ring[s_write++ & (RING_N - 1)] = (int16_t)v;
    }
    taskEXIT_CRITICAL(&s_lock);
}

/* In-place iterative radix-2 FFT */
static void fft(float *re, float *im, int n)
{
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        const float ang = -2.0f * (float)M_PI / len;
        const float wr = cosf(ang), wi = sinf(ang);
        for (int i = 0; i < n; i += len) {
            float cr = 1.0f, ci = 0.0f;
            for (int k = 0; k < len / 2; k++) {
                const int a = i + k, b = i + k + len / 2;
                const float tr = re[b] * cr - im[b] * ci;
                const float ti = re[b] * ci + im[b] * cr;
                re[b] = re[a] - tr;
                im[b] = im[a] - ti;
                re[a] += tr;
                im[a] += ti;
                const float ncr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = ncr;
            }
        }
    }
}

void spectrum_compute(float *bands, int band_count, uint32_t sample_rate)
{
    if (!s_window_ready) {
        for (int i = 0; i < FFT_N; i++) {
            s_window[i] = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * i / (FFT_N - 1));  /* Hann */
        }
        s_window_ready = true;
    }

    taskENTER_CRITICAL(&s_lock);
    const uint32_t start = s_write - FFT_N;
    for (int i = 0; i < FFT_N; i++) {
        s_re[i] = s_ring[(start + i) & (RING_N - 1)];
    }
    taskEXIT_CRITICAL(&s_lock);

    for (int i = 0; i < FFT_N; i++) {
        s_re[i] *= s_window[i];
        s_im[i] = 0.0f;
    }
    fft(s_re, s_im, FFT_N);

    /* Full-scale sine with Hann window peaks at 32768 * N / 4 */
    const float ref = 32768.0f * FFT_N / 4.0f;
    const float bin_hz = (float)sample_rate / FFT_N;
    const float ratio = powf(FREQ_MAX / FREQ_MIN, 1.0f / band_count);
    float f_lo = FREQ_MIN;

    for (int b = 0; b < band_count; b++) {
        const float f_hi = f_lo * ratio;
        int k_lo = (int)(f_lo / bin_hz);
        int k_hi = (int)(f_hi / bin_hz);
        if (k_lo < 1) {
            k_lo = 1;
        }
        if (k_hi <= k_lo) {
            k_hi = k_lo + 1;
        }
        if (k_hi > FFT_N / 2) {
            k_hi = FFT_N / 2;
        }
        float peak = 0.0f;
        for (int k = k_lo; k < k_hi; k++) {
            const float mag = sqrtf(s_re[k] * s_re[k] + s_im[k] * s_im[k]);
            if (mag > peak) {
                peak = mag;
            }
        }
        float db = 20.0f * log10f(peak / ref + 1e-9f);
        float level = (db - DB_FLOOR) / -DB_FLOOR;
        bands[b] = level < 0.0f ? 0.0f : (level > 1.0f ? 1.0f : level);
        f_lo = f_hi;
    }
}
