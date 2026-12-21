// Sound through the Communicator add-on: ICS43434 I2S microphone and MAX98357A I2S amplifier.
// Both share the word-select pin, so only one direction runs at a time.
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define AUDIO_RATE 16000            // recording rate (16-bit mono)

// Record into buf (up to max samples) until audio_stop(); returns at once. Samples are 16-bit mono.
bool audio_record_start(int16_t *buf, int max);
// Play n samples (16-bit mono) at rate; returns at once.
bool audio_play_start(const int16_t *buf, int n, int rate);
void audio_stop(void);
bool audio_busy(void);
int  audio_position(void);          // samples recorded or played so far
int  audio_level(void);             // 0..100, peak of the last ~30 ms
void audio_set_volume(int percent); // playback, 0..100
void audio_set_volume_pm(int permille); // the same in 1/1000, for quiet levels

// Streamed playback (web radio): open at a rate, then write 16-bit mono samples from your own task;
// a write blocks until the I2S buffers take them. audio_stream_write returns false once
// audio_stop() asked to stop (then close). audio_stream_rate changes the rate of an open stream.
bool audio_stream_open(int rate);
bool audio_stream_write(const int16_t *buf, int n);
bool audio_stream_rate(int rate);
void audio_stream_close(void);

// WAV files: 16-bit mono written; PCM 8/16-bit, mono/stereo, any rate read (converted to 16-bit
// mono). Loaded buffers are in PSRAM (caller frees).
bool wav_save(const char *path, const int16_t *buf, int n, int rate);
int16_t *wav_load(const char *path, int *n, int *rate, const char **err);
