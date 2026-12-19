/**
 * @file mixer_vadpcm.h
 * @brief Describing a resident VADPCM waveform to the mixer
 *
 * A caller that keeps VADPCM frames in RDRAM itself (not through #wav64_t)
 * fills a #waveform_t with format #WAVEFORM_FORMAT_VADPCM, bits 16, channels
 * 1, `mem` pointing at the frames (9 bytes per 16 samples at 4 bits, 16-byte
 * aligned, frame i of channel 0 at mem + i * #VADPCM_FRAME_BYTES), `len` the
 * sample count, and `codec` pointing at a #waveform_vadpcm_t that stays valid
 * for the waveform's lifetime. `state_size` must be 16 when the waveform
 * loops (the mixer then seeds a 16-byte decoder state kept per channel,
 * allocated once by mixer_init, and copies #waveform_vadpcm_t::loop_state
 * into it on every wrap) and may be 0 for a one-shot. Starting such a
 * waveform does not allocate. Seeking to a nonzero position needs a `read` callback that
 * restores the decoder state; a resident waveform without one is started at
 * 0 or at its loop start.
 */
#ifndef LIBDRAGON_MIXER_VADPCM_H
#define LIBDRAGON_MIXER_VADPCM_H

#include <stdint.h>

/**
 * Bytes of VADPCM codebook data per channel: eight predictor vectors
 * (128 bytes) followed by the first three samples decoded at the loop start
 * (plus one halfword of padding). Must match the WAV64 on-disk layout and the
 * mixer ucode DMA size.
 */
#define VADPCM_CODEBOOK_STRIDE  136

/**
 * @brief Size in bytes of a VADPCM frame with residuals of `bits` bits.
 *
 * One control byte plus 16 residuals: 9 bytes for the classic 4-bit encoding,
 * 7 for 3-bit, 5 for 2-bit. Frames always hold 16 samples.
 */
#define VADPCM_FRAME_BYTES(bits)  (2*(bits) + 1)

/** @brief Codec side-data for #WAVEFORM_FORMAT_VADPCM waveforms. */
typedef struct {
	/** Predictor codebook in RDRAM (must stay valid for the waveform lifetime). */
	void *codebook;
	/**
	 * Decoder state at the loop start (16-byte vector), or NULL if the
	 * waveform does not loop / loop state is unknown. Used by the RSP on
	 * cached-loop wraps.
	 */
	void *loop_state;
	/**
	 * Bits per residual in the bitstream: 2, 3 or 4. Framing, codebook, state
	 * and predictor order do not change with it, only the payload packing
	 * (see #VADPCM_GROUP_OFFSET) and thus #VADPCM_FRAME_BYTES.
	 */
	uint8_t bits;
} waveform_vadpcm_t;

#endif
