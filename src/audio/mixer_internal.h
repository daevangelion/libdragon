/**
 * @file mixer_internal.h
 * @author Giovanni Bajo <giovannibajo@gmail.com>
 */
#ifndef LIBDRAGON_MIXER_INTERNAL_H
#define LIBDRAGON_MIXER_INTERNAL_H

#include <stdint.h>
#include <stdbool.h>

/** @brief RSPQ overlay ID assigned to the mixer ucode */
extern uint32_t __mixer_overlay_id;

/** @brief Profile slots for mixer / xm64 / mid64 / vadpcm (see #__mixer_profile_init).
 *  Base must match #PROFILE_SLOT_AUDIO in profile.h (kept numeric here so this
 *  header stays includable from host tools that share wav64_internal.h). */
enum {
	PS_MIXER = 0,       ///< mixer_try_play
	PS_XM_TICK,         ///< xm64 tick callback (sequencing + channel sync)
	PS_XM_GETPOS,       ///< xm64: sync sample_position from mixer
	PS_XM_LIBXM,        ///< xm64: xm_tick (libxm sequencer)
	PS_XM_SYNC,         ///< xm64: play/pos/freq/vol sync to mixer
	PS_MID_TICK,        ///< mid64 tick callback (MIDI + synth process)
	PS_MID_PROCESS,     ///< mid64: midi_target process (sf64 envelopes)
	PS_MID_DISPATCH,    ///< mid64: decode + dispatch MIDI events
	PS_MIXER_EXEC,      ///< mixer_exec
	PS_MIXER_PREP,      ///< update_loops + refresh_chtbl + round_length
	PS_MIXER_EMIT,      ///< mixer_emit_round
	PS_MIXER_FETCH,     ///< emit phase A: freq sync + samplebuffer fetch
	PS_SBUF_GET,        ///< samplebuffer_get
	PS_VADPCM_READ,     ///< waveform_vadpcm_read_compressed
	PS_VADPCM_HUFF,     ///< huffv_decompress
	PS_VADPCM_IO,       ///< plain VADPCM DMA/read
	PS_MIXER_CMD,       ///< emit phase B: volumes + rspq MIX_CHANNEL/FLUSH
	PS_MIXER_VOL,       ///< cmd: mixer_channel_volumes
	PS_MIXER_DMAWAIT,   ///< cmd: mixer_wait_channel_dma (should be ~0 user time)
	PS_MIXER_RSPQ,      ///< cmd: rspq MIX_CHANNEL / SETSTATE / FLUSH
	PS_MIXER_ADVANCE,   ///< mixer_advance
	PS_MIXER_SEEK,      ///< mixer_ch_seek
	PS_MIXER_PREFETCH,  ///< mixer_prefetch_next
};

#include "mixer_vadpcm.h"

/** @brief Register mixer profile slots with #profile_init. */
void __mixer_profile_init(void);

/**
 * @brief Rounds: how the CPU knows what the RSP has already read.
 *
 * The CPU queues mix rounds without waiting for them, so the input windows it
 * hands out stay live until the RSP gets to them. Each round carries an id
 * that MIX_FLUSH writes back to RDRAM once the round is over.
 * #mixer_poll_async waits for the round that closed the poll
 * MIXER_POLL_LOOKAHEAD polls ago before starting a new one, which is what
 * keeps samplebuffer refills from overwriting live windows. Ids start at 1,
 * so 0 means "no round".
 * @{
 */

/** @brief True if the RSP has finished the given round. */
bool __mixer_round_done(uint32_t id);

/** @brief Wait for the RSP to finish the given round. */
void __mixer_round_wait(uint32_t id);

/** @} */

/**
 * @brief Copy a block of RDRAM onto another one through the mixer ucode.
 *
 * What the RSP brings here is ordering: the copy runs where it is enqueued,
 * which is what mirroring data that an audio codec overlay has been asked to
 * write, and may not have written yet, requires (see #waveform_t::rsp_written).
 *
 * Both addresses and the length must be 8-byte aligned. Returns false if the
 * mixer is not running, leaving the copy to the caller.
 */
bool __mixer_rdram_copy(void *dst, void *src, int nbytes);

/**
 * @brief Output samples the CPU may mix without ever waiting for the RSP.
 *
 * The span sample buffers are sized for. Callers that size their own buffers
 * (xm64) have to use the same figure.
 */
int __mixer_inflight_samples(void);

#endif
