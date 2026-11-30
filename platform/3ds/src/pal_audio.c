#include <3ds.h>
#include <libsnd.h>
#include <libspu.h>
#include <libpress.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Constants & Hardware Parameters
 * ========================================================================= */

#define PAL_SAMPLE_RATE    44100
#define MIX_BUF_FRAMES     512
#define NUM_WAVEBUFS       4
#define MIX_SUBBLOCK       64

#define SPU_NUM_VOICES     24
#define SPU_RAM_SIZE       (512 * 1024)
#define SPU_ALLOC_BASE     0x1010
#define SPU_MAX_ALLOCS     256

#define MAX_VABS           4
#define MAX_VAB_PROGS      128
#define MAX_VAB_TONES      16
#define MAX_VAB_VAGS       256
#define MAX_SEQS           4
#define SEQ_MAX_MIDI_CH    16

#define XA_QUEUE_CAP       16
#define XA_MAX_FRAMES_SEC  4032

/* =========================================================================
 * Little/Big-Endian Unaligned Readers
 * ========================================================================= */

static inline uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static inline uint32_t read_be24(const uint8_t *p)
{
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}

static inline uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static inline int16_t clamp_s16(int32_t v)
{
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

/* =========================================================================
 * SPU RAM & Allocator
 * ========================================================================= */

typedef struct {
    uint32_t addr;
    uint32_t size;
    bool used;
} SpuAllocBlock;

static uint8_t sSpuRam[SPU_RAM_SIZE];
static SpuAllocBlock sSpuAllocs[SPU_MAX_ALLOCS];
static uint32_t sSpuTransAddr = SPU_ALLOC_BASE;
static long sSpuTransMode = SPU_TRANSFER_BY_DMA;

static void spu_alloc_init(void)
{
    memset(sSpuAllocs, 0, sizeof(sSpuAllocs));
    sSpuAllocs[0].addr = SPU_ALLOC_BASE;
    sSpuAllocs[0].size = SPU_RAM_SIZE - SPU_ALLOC_BASE;
    sSpuAllocs[0].used = false;
}

static uint32_t spu_alloc_internal(uint32_t req_size)
{
    if (req_size == 0) req_size = 16;
    req_size = (req_size + 15u) & ~15u;

    for (int i = 0; i < SPU_MAX_ALLOCS; i++) {
        if (!sSpuAllocs[i].used && sSpuAllocs[i].size >= req_size) {
            uint32_t addr = sSpuAllocs[i].addr;
            uint32_t rem = sSpuAllocs[i].size - req_size;
            sSpuAllocs[i].used = true;
            sSpuAllocs[i].size = req_size;
            if (rem > 0) {
                for (int j = 0; j < SPU_MAX_ALLOCS; j++) {
                    if (sSpuAllocs[j].size == 0) {
                        sSpuAllocs[j].addr = addr + req_size;
                        sSpuAllocs[j].size = rem;
                        sSpuAllocs[j].used = false;
                        break;
                    }
                }
            }
            return addr;
        }
    }
    return 0;
}

static void spu_free_internal(uint32_t addr)
{
    if (addr < SPU_ALLOC_BASE) return;
    int idx = -1;
    for (int i = 0; i < SPU_MAX_ALLOCS; i++) {
        if (sSpuAllocs[i].used && sSpuAllocs[i].addr == addr) {
            sSpuAllocs[i].used = false;
            idx = i;
            break;
        }
    }
    if (idx < 0) return;

    /* Coalesce adjacent free blocks */
    bool merged = true;
    while (merged) {
        merged = false;
        for (int i = 0; i < SPU_MAX_ALLOCS; i++) {
            if (sSpuAllocs[i].size == 0 || sSpuAllocs[i].used) continue;
            uint32_t end_i = sSpuAllocs[i].addr + sSpuAllocs[i].size;
            for (int j = 0; j < SPU_MAX_ALLOCS; j++) {
                if (i == j || sSpuAllocs[j].size == 0 || sSpuAllocs[j].used) continue;
                if (sSpuAllocs[j].addr == end_i) {
                    sSpuAllocs[i].size += sSpuAllocs[j].size;
                    sSpuAllocs[j].addr = 0;
                    sSpuAllocs[j].size = 0;
                    merged = true;
                    break;
                }
            }
            if (merged) break;
        }
    }
}

/* =========================================================================
 * PS1 SPU ADPCM Decoder & Encoder
 * ========================================================================= */

static const int32_t kSpuAdpcmF0[5] = { 0, 60, 115, 98, 122 };
static const int32_t kSpuAdpcmF1[5] = { 0, 0, -52, -55, -60 };

static void spu_decode_adpcm_block(const uint8_t *blk, int16_t out[28],
                                   int32_t *old, int32_t *older, uint8_t *flags_out)
{
    uint8_t header = blk[0];
    uint8_t flags = blk[1];
    int shift = header & 0x0F;
    int filter = (header >> 4) & 0x0F;

    if (shift > 12) shift = 9;
    if (filter > 4) filter = 0;

    int32_t f0 = kSpuAdpcmF0[filter];
    int32_t f1 = kSpuAdpcmF1[filter];
    int32_t s1 = *old;
    int32_t s2 = *older;

    for (int i = 0; i < 14; i++) {
        uint8_t byte = blk[2 + i];
        for (int n = 0; n < 2; n++) {
            int16_t nib = (n == 0) ? (int16_t)((uint16_t)(byte & 0x0F) << 12)
                                   : (int16_t)((uint16_t)(byte & 0xF0) << 8);
            int32_t delta = (int32_t)nib >> shift;
            int32_t pred = (s1 * f0 + s2 * f1 + 32) >> 6;
            int32_t sample = clamp_s16(delta + pred);
            out[i * 2 + n] = (int16_t)sample;
            s2 = s1;
            s1 = sample;
        }
    }

    *old = s1;
    *older = s2;
    if (flags_out) *flags_out = flags;
}

/* =========================================================================
 * SPU Voice State & ADSR
 * ========================================================================= */

typedef enum {
    ADSR_OFF = 0,
    ADSR_ATTACK,
    ADSR_DECAY,
    ADSR_SUSTAIN,
    ADSR_RELEASE
} AdsrPhase;

typedef struct {
    bool active;
    uint32_t start_addr;
    uint32_t cur_addr;
    uint32_t loop_addr;

    int16_t vol_l;
    int16_t vol_r;
    uint16_t pitch;

    /* ADSR parameters */
    uint8_t ar;       /* 0..127 */
    uint8_t dr;       /* 0..15 */
    uint8_t sr;       /* 0..127 */
    uint8_t rr;       /* 0..31 */
    uint8_t sl;       /* 0..15 */
    bool a_exp;
    bool s_exp;
    bool s_dec;
    bool r_exp;

    AdsrPhase adsr_phase;
    int32_t env_level;     /* 0..0x7FFF */
    uint32_t env_cycles;

    /* ADPCM decode state */
    int16_t block_pcm[28];
    uint8_t block_flags;
    int block_pos;
    int32_t old;
    int32_t older;
    int16_t cur_sample;
    int16_t next_sample;
    uint32_t phase_fp;     /* 16.16 fixed point */

    bool reverb;

    /* LIBSND ownership tracking */
    int8_t owner_vab;
    int8_t owner_seq;
    int8_t owner_ch;
    int16_t owner_prog;
    int16_t owner_tone;
    int16_t owner_note;
    uint32_t age;
} SpuVoice;

static SpuVoice sVoices[SPU_NUM_VOICES];
static uint32_t sVoiceAgeCounter = 1;

static int32_t sSpuMVolL = 0x3FFF;
static int32_t sSpuMVolR = 0x3FFF;
static int32_t sSpuCdVolL = 0;
static int32_t sSpuCdVolR = 0;
static bool sSpuCdMix = true;

static bool sReverbOn = false;
static int32_t sReverbDepthL = 0;
static int32_t sReverbDepthR = 0;

/* Simple stereo delay-comb reverb buffer (~80 ms) */
#define REVERB_BUF_LEN 4096
static int32_t sReverbBufL[REVERB_BUF_LEN];
static int32_t sReverbBufR[REVERB_BUF_LEN];
static int sReverbPos = 0;

/* SPU IRQ & Decoded Data buffer */
static bool sSpuIrqEnabled = false;
static uint32_t sSpuIrqAddr = 0x100;
static void (*sSpuIrqCb)(void) = NULL;
static void (*sSpuTransferCb)(void) = NULL;
static volatile bool sPendingSpuIrq = false;

static int16_t sCdDecodeL[0x200];
static int16_t sCdDecodeR[0x200];
static int sCdDecodeWritePos = 0;

/* =========================================================================
 * LIBSND VAB & SEQ State
 * ========================================================================= */

typedef struct {
    uint8_t prior;
    uint8_t mode;
    uint8_t vol;
    uint8_t pan;
    uint8_t center;
    uint8_t shift;
    uint8_t min_note;
    uint8_t max_note;
    uint16_t adsr1;
    uint16_t adsr2;
    uint16_t prog;
    uint16_t vag;
} VabTone;

typedef struct {
    uint8_t tones;
    uint8_t mvol;
    uint8_t mpan;
    uint8_t mode;
} VabProg;

typedef struct {
    bool open;
    bool body_loaded;
    uint16_t num_progs;
    uint16_t num_tones;
    uint16_t num_vags;
    uint8_t mvol;
    uint8_t pan;
    VabProg progs[MAX_VAB_PROGS];
    VabTone tones[MAX_VAB_PROGS][MAX_VAB_TONES];
    uint32_t vag_sizes[MAX_VAB_VAGS];
    uint32_t vag_spu_addr[MAX_VAB_VAGS];
    uint32_t spu_base;
    uint32_t total_vag_size;
} VabBank;

typedef struct {
    bool open;
    int state; /* SS_STOP=0, SS_PLAY=1, SS_PAUSE=2 */
    short vab_id;
    const uint8_t *data;
    uint32_t data_offset;
    uint32_t cur_pos;
    uint32_t loop_start_pos;
    uint8_t running_status;
    uint8_t loop_start_running;
    uint16_t ppqn;
    uint32_t tempo_us;
    uint32_t next_delta_ticks;
    double tick_accum;

    short loop_count;
    short loops_done;

    int16_t vol_l;
    int16_t vol_r;
    int16_t fade_start_l;
    int16_t fade_start_r;
    int16_t fade_target_l;
    int16_t fade_target_r;
    uint32_t fade_samples_total;
    uint32_t fade_samples_done;

    uint8_t ch_prog[SEQ_MAX_MIDI_CH];
    uint8_t ch_vol[SEQ_MAX_MIDI_CH];
    uint8_t ch_pan[SEQ_MAX_MIDI_CH];
    uint8_t last_nrpn_msb[SEQ_MAX_MIDI_CH];
} SeqPlayer;

static VabBank sVabs[MAX_VABS];
static SeqPlayer sSeqs[MAX_SEQS];
static int sReservedVoices = 24;
static bool sSsStarted = false;

/* =========================================================================
 * CD-XA Streaming Decoder & Queue
 * ========================================================================= */

typedef struct {
    int16_t pcm[XA_MAX_FRAMES_SEC * 2]; /* interleaved L, R */
    int frame_count;
    int sample_rate; /* 18900 or 37800 */
    int lba;
} XaSectorSlot;

static XaSectorSlot sXaQueue[XA_QUEUE_CAP];
static int sXaQueueHead = 0;
static int sXaQueueTail = 0;
static int sXaQueueCount = 0;

static int32_t sXaOldL = 0, sXaOlderL = 0;
static int32_t sXaOldR = 0, sXaOlderR = 0;

static int sXaCurFrame = 0;
static uint32_t sXaPhaseNum = 0;
static int16_t sXaPrevL = 0, sXaPrevR = 0;
static int16_t sXaNextL = 0, sXaNextR = 0;
static bool sXaHasSample = false;

static bool sXaActive = false;
static int sXaReportedLba = 0;
static uint32_t sXaIdleSamples = 0;

static const int32_t kXaAdpcmF0[4] = { 0, 60, 115, 98 };
static const int32_t kXaAdpcmF1[4] = { 0, 0, -52, -55 };

static int16_t xa_decode_sample(int32_t nib, int shift, int filter,
                                int32_t *old, int32_t *older)
{
    int32_t delta = nib >> shift;
    int32_t pred = (*old * kXaAdpcmF0[filter] + *older * kXaAdpcmF1[filter] + 32) >> 6;
    int32_t s = clamp_s16(delta + pred);
    *older = *old;
    *old = s;
    return (int16_t)s;
}

static void xa_decode_sector(const uint8_t *raw2352, int lba, XaSectorSlot *slot)
{
    uint8_t coding = raw2352[19];
    bool stereo = (coding & 0x03) == 1;
    int sample_rate = ((coding >> 2) & 0x03) ? 18900 : 37800;
    bool is_8bit = ((coding >> 4) & 0x03) == 1;

    slot->sample_rate = sample_rate;
    slot->lba = lba;
    int out_idx = 0;

    const uint8_t *payload = raw2352 + 24;
    for (int sg_idx = 0; sg_idx < 18; sg_idx++) {
        const uint8_t *sg = payload + sg_idx * 128;

        if (!is_8bit) {
            uint8_t params[8];
            for (int u = 0; u < 4; u++) params[u] = sg[u];
            for (int u = 0; u < 4; u++) params[4 + u] = sg[8 + u];

            if (stereo) {
                for (int pair = 0; pair < 4; pair++) {
                    int uL = pair * 2;
                    int uR = pair * 2 + 1;
                    int shL = params[uL] & 0x0F; if (shL > 12) shL = 9;
                    int flL = (params[uL] >> 4) & 0x03;
                    int shR = params[uR] & 0x0F; if (shR > 12) shR = 9;
                    int flR = (params[uR] >> 4) & 0x03;

                    for (int s = 0; s < 28; s++) {
                        uint8_t b = sg[16 + s * 4 + pair];
                        int32_t nL = (int16_t)((uint16_t)(b & 0x0F) << 12);
                        int32_t nR = (int16_t)((uint16_t)(b & 0xF0) << 8);
                        slot->pcm[out_idx++] = xa_decode_sample(nL, shL, flL, &sXaOldL, &sXaOlderL);
                        slot->pcm[out_idx++] = xa_decode_sample(nR, shR, flR, &sXaOldR, &sXaOlderR);
                    }
                }
            } else {
                for (int u = 0; u < 8; u++) {
                    int sh = params[u] & 0x0F; if (sh > 12) sh = 9;
                    int fl = (params[u] >> 4) & 0x03;
                    int byte_off = u >> 1;
                    bool hi = (u & 1) != 0;

                    for (int s = 0; s < 28; s++) {
                        uint8_t b = sg[16 + s * 4 + byte_off];
                        int32_t nib = hi ? (int16_t)((uint16_t)(b & 0xF0) << 8)
                                         : (int16_t)((uint16_t)(b & 0x0F) << 12);
                        int16_t v = xa_decode_sample(nib, sh, fl, &sXaOldL, &sXaOlderL);
                        slot->pcm[out_idx++] = v;
                        slot->pcm[out_idx++] = v;
                    }
                }
            }
        } else {
            /* 8-bit ADPCM: 4 sound units per sound group */
            uint8_t params[4];
            for (int u = 0; u < 4; u++) params[u] = sg[u];

            if (stereo) {
                for (int pair = 0; pair < 2; pair++) {
                    int uL = pair * 2;
                    int uR = pair * 2 + 1;
                    int shL = params[uL] & 0x0F; if (shL > 8) shL = 8;
                    int flL = (params[uL] >> 4) & 0x03;
                    int shR = params[uR] & 0x0F; if (shR > 8) shR = 8;
                    int flR = (params[uR] >> 4) & 0x03;

                    for (int s = 0; s < 28; s++) {
                        int32_t nL = (int16_t)((uint16_t)sg[16 + s * 4 + uL] << 8);
                        int32_t nR = (int16_t)((uint16_t)sg[16 + s * 4 + uR] << 8);
                        slot->pcm[out_idx++] = xa_decode_sample(nL, shL, flL, &sXaOldL, &sXaOlderL);
                        slot->pcm[out_idx++] = xa_decode_sample(nR, shR, flR, &sXaOldR, &sXaOlderR);
                    }
                }
            } else {
                for (int u = 0; u < 4; u++) {
                    int sh = params[u] & 0x0F; if (sh > 8) sh = 8;
                    int fl = (params[u] >> 4) & 0x03;
                    for (int s = 0; s < 28; s++) {
                        int32_t n = (int16_t)((uint16_t)sg[16 + s * 4 + u] << 8);
                        int16_t v = xa_decode_sample(n, sh, fl, &sXaOldL, &sXaOlderL);
                        slot->pcm[out_idx++] = v;
                        slot->pcm[out_idx++] = v;
                    }
                }
            }
        }
    }

    slot->frame_count = out_idx / 2;
}

/* =========================================================================
 * NDSP Output & Audio Lock
 * ========================================================================= */

static LightLock sAudioLock;
static bool sAudioInited = false;
static ndspWaveBuf sWaveBufs[NUM_WAVEBUFS];
static int16_t *sWavePcmPool = NULL;

static void mix_audio_frames(int16_t *out, int nframes);

static void refill_wavebufs(bool try_lock)
{
    if (!sAudioInited || !sWavePcmPool) return;

    if (try_lock) {
        if (LightLock_TryLock(&sAudioLock) != 0) {
            return;
        }
    } else {
        LightLock_Lock(&sAudioLock);
    }

    for (int i = 0; i < NUM_WAVEBUFS; i++) {
        if (sWaveBufs[i].status == NDSP_WBUF_DONE || sWaveBufs[i].status == NDSP_WBUF_FREE) {
            mix_audio_frames(sWaveBufs[i].data_pcm16, MIX_BUF_FRAMES);

            DSP_FlushDataCache(sWaveBufs[i].data_pcm16,
                               (u32)(MIX_BUF_FRAMES * 2 * sizeof(int16_t)));
            ndspChnWaveBufAdd(0, &sWaveBufs[i]);
        }
    }

    LightLock_Unlock(&sAudioLock);
}

static void audio_ndsp_callback(void *arg)
{
    (void)arg;
    refill_wavebufs(false);
}

static void ensure_audio_init(void)
{
    if (sAudioInited) return;

    LightLock_Init(&sAudioLock);
    spu_alloc_init();
    memset(sVoices, 0, sizeof(sVoices));
    memset(sVabs, 0, sizeof(sVabs));
    memset(sSeqs, 0, sizeof(sSeqs));

    sWavePcmPool = (int16_t *)linearAlloc(NUM_WAVEBUFS * MIX_BUF_FRAMES * 2 * sizeof(int16_t));
    if (sWavePcmPool) {
        memset(sWavePcmPool, 0, NUM_WAVEBUFS * MIX_BUF_FRAMES * 2 * sizeof(int16_t));
        ndspChnReset(0);
        ndspSetOutputMode(NDSP_OUTPUT_STEREO);
        ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
        ndspChnSetRate(0, (float)PAL_SAMPLE_RATE);
        ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
        float mix[12] = { 1.0f, 1.0f, 0.0f };
        ndspChnSetMix(0, mix);

        for (int i = 0; i < NUM_WAVEBUFS; i++) {
            memset(&sWaveBufs[i], 0, sizeof(ndspWaveBuf));
            sWaveBufs[i].data_pcm16 = sWavePcmPool + i * MIX_BUF_FRAMES * 2;
            sWaveBufs[i].nsamples = MIX_BUF_FRAMES;
            sWaveBufs[i].looping = false;
            DSP_FlushDataCache(sWaveBufs[i].data_pcm16,
                               (u32)(MIX_BUF_FRAMES * 2 * sizeof(int16_t)));
            ndspChnWaveBufAdd(0, &sWaveBufs[i]);
        }
        ndspSetCallback(audio_ndsp_callback, NULL);
    }

    sAudioInited = true;
}

void pal_audio_shutdown(void)
{
    if (!sAudioInited) return;
    ndspSetCallback(NULL, NULL);
    ndspChnWaveBufClear(0);
    ndspChnReset(0);
    LightLock_Lock(&sAudioLock);
    sAudioInited = false;
    if (sWavePcmPool) {
        linearFree(sWavePcmPool);
        sWavePcmPool = NULL;
    }
    LightLock_Unlock(&sAudioLock);
}

/* =========================================================================
 * Voice Helpers (Caller holds sAudioLock)
 * ========================================================================= */

static void voice_load_block(SpuVoice *v)
{
    uint32_t addr = v->cur_addr & ~15u;
    if (addr + 16 > SPU_RAM_SIZE) {
        v->active = false;
        v->adsr_phase = ADSR_OFF;
        return;
    }
    spu_decode_adpcm_block(sSpuRam + addr, v->block_pcm, &v->old, &v->older, &v->block_flags);
    if (v->block_flags & 0x04) {
        v->loop_addr = addr;
    }
    v->block_pos = 0;
}

static int16_t voice_next_sample(SpuVoice *v)
{
    if (!v->active) return 0;

    if (v->block_pos >= 28) {
        if (v->block_flags & 0x01) {
            if (v->block_flags & 0x02) {
                v->cur_addr = v->loop_addr;
            } else {
                v->active = false;
                v->adsr_phase = ADSR_OFF;
                return 0;
            }
        } else {
            v->cur_addr += 16;
        }
        voice_load_block(v);
        if (!v->active) return 0;
    }

    return v->block_pcm[v->block_pos++];
}

static void voice_key_on(int idx)
{
    if (idx < 0 || idx >= SPU_NUM_VOICES) return;
    SpuVoice *v = &sVoices[idx];
    uint32_t addr = v->start_addr & ~15u;
    if (addr < SPU_ALLOC_BASE || addr + 16 > SPU_RAM_SIZE) {
        v->active = false;
        v->adsr_phase = ADSR_OFF;
        return;
    }
    v->active = true;
    v->cur_addr = addr;
    v->loop_addr = addr;
    v->old = 0;
    v->older = 0;
    v->phase_fp = 0;
    v->adsr_phase = ADSR_ATTACK;
    v->env_level = 0;
    v->env_cycles = 0;
    v->age = sVoiceAgeCounter++;

    voice_load_block(v);
    if (v->active) {
        v->cur_sample = voice_next_sample(v);
        v->next_sample = voice_next_sample(v);
    }
}

static void voice_key_off(int idx)
{
    if (idx < 0 || idx >= SPU_NUM_VOICES) return;
    SpuVoice *v = &sVoices[idx];
    if (v->active && v->adsr_phase != ADSR_RELEASE && v->adsr_phase != ADSR_OFF) {
        v->adsr_phase = ADSR_RELEASE;
        v->env_cycles = 0;
    }
}

static void voice_set_adsr_from_regs(SpuVoice *v, uint16_t adsr1, uint16_t adsr2)
{
    v->sl = (uint8_t)(adsr1 & 0x0F);
    v->dr = (uint8_t)((adsr1 >> 4) & 0x0F);
    v->ar = (uint8_t)((adsr1 >> 8) & 0x7F);
    v->a_exp = ((adsr1 >> 15) & 1) != 0;

    v->rr = (uint8_t)(adsr2 & 0x1F);
    v->r_exp = ((adsr2 >> 5) & 1) != 0;
    v->sr = (uint8_t)((adsr2 >> 6) & 0x7F);
    v->s_dec = ((adsr2 >> 13) & 1) != 0;
    v->s_exp = ((adsr2 >> 14) & 1) != 0;
}

static void voice_step_adsr(SpuVoice *v)
{
    if (!v->active || v->adsr_phase == ADSR_OFF) return;

    int32_t rate = 0;
    bool exp_mode = false;
    bool decreasing = false;

    switch (v->adsr_phase) {
    case ADSR_ATTACK:
        if (v->ar >= 0x7F) return;
        rate = v->ar;
        exp_mode = v->a_exp;
        decreasing = false;
        break;
    case ADSR_DECAY:
        rate = (int32_t)v->dr << 2;
        exp_mode = true;
        decreasing = true;
        break;
    case ADSR_SUSTAIN:
        if (v->sr >= 0x7F) return;
        rate = v->sr;
        exp_mode = v->s_exp;
        decreasing = v->s_dec;
        break;
    case ADSR_RELEASE:
        if (v->rr >= 0x1F) return;
        rate = (int32_t)v->rr << 2;
        exp_mode = v->r_exp;
        decreasing = true;
        break;
    default:
        return;
    }

    int shift = rate >> 2;
    uint32_t period = (shift > 11) ? (1u << (shift - 11)) : 1u;
    if (!decreasing && exp_mode && v->env_level > 0x6000) {
        period <<= 2;
    }

    if (++v->env_cycles < period) return;
    v->env_cycles = 0;

    int32_t step = decreasing ? -(8 - (rate & 3)) : (7 - (rate & 3));
    if (shift < 11) {
        step <<= (11 - shift);
    }
    if (decreasing && exp_mode) {
        step = (step * v->env_level) >> 15;
        if (step == 0 && v->env_level > 0) step = -1;
    }

    v->env_level += step;

    if (v->adsr_phase == ADSR_ATTACK) {
        if (v->env_level >= 0x7FFF) {
            v->env_level = 0x7FFF;
            v->adsr_phase = ADSR_DECAY;
            v->env_cycles = 0;
        }
    } else if (v->adsr_phase == ADSR_DECAY) {
        int32_t target = ((int32_t)v->sl + 1) * 0x800 - 1;
        if (v->env_level <= target) {
            if (v->env_level < 0) v->env_level = 0;
            v->adsr_phase = ADSR_SUSTAIN;
            v->env_cycles = 0;
        }
    } else if (v->adsr_phase == ADSR_SUSTAIN) {
        if (v->env_level >= 0x7FFF) v->env_level = 0x7FFF;
        if (v->env_level <= 0) v->env_level = 0;
    } else if (v->adsr_phase == ADSR_RELEASE) {
        if (v->env_level <= 0) {
            v->env_level = 0;
            v->adsr_phase = ADSR_OFF;
            v->active = false;
        }
    }
}

/* =========================================================================
 * LIBSND Sequencer & Key-On Helpers (Caller holds sAudioLock)
 * ========================================================================= */

static int alloc_voice_for_libsnd(void)
{
    int limit = sReservedVoices;
    if (limit > SPU_NUM_VOICES) limit = SPU_NUM_VOICES;
    if (limit <= 0) return -1;

    for (int i = 0; i < limit; i++) {
        if (!sVoices[i].active) return i;
    }

    /* Prefer stealing a voice in RELEASE phase, then oldest active voice */
    int best = 0;
    bool best_rel = (sVoices[0].adsr_phase == ADSR_RELEASE);
    uint32_t best_age = sVoices[0].age;
    for (int i = 1; i < limit; i++) {
        bool rel = (sVoices[i].adsr_phase == ADSR_RELEASE);
        if ((rel && !best_rel) || (rel == best_rel && sVoices[i].age < best_age)) {
            best = i;
            best_rel = rel;
            best_age = sVoices[i].age;
        }
    }
    return best;
}

static uint16_t note_to_spu_pitch(int note, int fine, int center, int shift)
{
    float semis = (float)(note - center) + (float)(fine - shift) / 128.0f;
    float p = 4096.0f * exp2f(semis / 12.0f);
    if (p < 1.0f) p = 1.0f;
    if (p > 16383.0f) p = 16383.0f;
    return (uint16_t)(p + 0.5f);
}

static void calc_pan_scales(int pan, int32_t *out_l, int32_t *out_r)
{
    if (pan < 0) pan = 0;
    if (pan > 127) pan = 127;
    *out_l = (pan <= 64) ? 127 : (127 - pan) * 2;
    *out_r = (pan >= 64) ? 127 : pan * 2;
}

static int trigger_vab_tone(short vab_id, short prog, short tone_idx,
                            short note, short fine, short voll, short volr,
                            int8_t seq_id, int8_t midi_ch)
{
    if (vab_id < 0 || vab_id >= MAX_VABS) return -1;
    VabBank *vab = &sVabs[vab_id];
    if (!vab->open || !vab->body_loaded) return -1;
    if (prog < 0 || prog >= MAX_VAB_PROGS) return -1;
    if (tone_idx < 0 || tone_idx >= MAX_VAB_TONES) return -1;

    const VabProg *vp = &vab->progs[prog];
    const VabTone *vt = &vab->tones[prog][tone_idx];
    if (vt->vag == 0 || vt->vag >= MAX_VAB_VAGS) return -1;
    uint32_t spu_addr = vab->vag_spu_addr[vt->vag];
    if (spu_addr < SPU_ALLOC_BASE) return -1;

    int vidx = -1;
    if (seq_id >= 0) {
        /* Reuse existing voice for same (seq, ch, note, tone) if present */
        int limit = (sReservedVoices < SPU_NUM_VOICES) ? sReservedVoices : SPU_NUM_VOICES;
        for (int i = 0; i < limit; i++) {
            if (sVoices[i].active && sVoices[i].owner_seq == seq_id &&
                sVoices[i].owner_ch == midi_ch && sVoices[i].owner_note == note &&
                sVoices[i].owner_tone == tone_idx) {
                vidx = i;
                break;
            }
        }
    }
    if (vidx < 0) vidx = alloc_voice_for_libsnd();
    if (vidx < 0) return -1;

    int32_t vab_pl, vab_pr, prg_pl, prg_pr, ton_pl, ton_pr;
    calc_pan_scales(vab->pan, &vab_pl, &vab_pr);
    calc_pan_scales(vp->mpan, &prg_pl, &prg_pr);
    calc_pan_scales(vt->pan, &ton_pl, &ton_pr);

    double scale_l = ((double)voll / 127.0) * ((double)vab->mvol / 127.0) *
                     ((double)vp->mvol / 127.0) * ((double)vt->vol / 127.0) *
                     ((double)vab_pl / 127.0) * ((double)prg_pl / 127.0) *
                     ((double)ton_pl / 127.0);
    double scale_r = ((double)volr / 127.0) * ((double)vab->mvol / 127.0) *
                     ((double)vp->mvol / 127.0) * ((double)vt->vol / 127.0) *
                     ((double)vab_pr / 127.0) * ((double)prg_pr / 127.0) *
                     ((double)ton_pr / 127.0);

    SpuVoice *v = &sVoices[vidx];
    v->vol_l = (int16_t)(scale_l * 16383.0);
    v->vol_r = (int16_t)(scale_r * 16383.0);
    v->pitch = note_to_spu_pitch(note, fine, vt->center, vt->shift);
    v->start_addr = spu_addr;
    v->reverb = (vt->mode == 4);
    voice_set_adsr_from_regs(v, vt->adsr1, vt->adsr2);

    v->owner_vab = (int8_t)vab_id;
    v->owner_seq = seq_id;
    v->owner_ch = midi_ch;
    v->owner_prog = prog;
    v->owner_tone = tone_idx;
    v->owner_note = note;

    voice_key_on(vidx);
    return vidx;
}

static uint32_t seq_read_vlq(SeqPlayer *seq)
{
    uint32_t val = 0;
    for (int i = 0; i < 4; i++) {
        uint8_t b = seq->data[seq->cur_pos++];
        val = (val << 7) | (b & 0x7F);
        if (!(b & 0x80)) break;
    }
    return val;
}

static void seq_keyoff_all(short seq_id)
{
    int limit = (sReservedVoices < SPU_NUM_VOICES) ? sReservedVoices : SPU_NUM_VOICES;
    for (int i = 0; i < limit; i++) {
        if (sVoices[i].active && sVoices[i].owner_seq == seq_id) {
            voice_key_off(i);
        }
    }
}

static void seq_step_subblock(SeqPlayer *seq, int nframes)
{
    if (!seq->open || seq->state != SS_PLAY || !seq->data) return;

    /* Volume fade (crescendo / decrescendo) */
    if (seq->fade_samples_total > 0) {
        seq->fade_samples_done += (uint32_t)nframes;
        if (seq->fade_samples_done >= seq->fade_samples_total) {
            seq->vol_l = seq->fade_target_l;
            seq->vol_r = seq->fade_target_r;
            seq->fade_samples_total = 0;
        } else {
            double t = (double)seq->fade_samples_done / (double)seq->fade_samples_total;
            seq->vol_l = (int16_t)(seq->fade_start_l + t * (seq->fade_target_l - seq->fade_start_l));
            seq->vol_r = (int16_t)(seq->fade_start_r + t * (seq->fade_target_r - seq->fade_start_r));
        }
    }

    double tempo = (seq->tempo_us > 0) ? (double)seq->tempo_us : 500000.0;
    double ticks_per_sample = ((double)seq->ppqn * 1000000.0) / (tempo * (double)PAL_SAMPLE_RATE);
    seq->tick_accum += ticks_per_sample * (double)nframes;

    int safety = 0;
    while (seq->state == SS_PLAY && seq->tick_accum >= (double)seq->next_delta_ticks && safety++ < 256) {
        seq->tick_accum -= (double)seq->next_delta_ticks;

        uint8_t st = seq->data[seq->cur_pos];
        if (st & 0x80) {
            if (st != 0xFF) seq->running_status = st;
            seq->cur_pos++;
        } else {
            st = seq->running_status;
        }

        if (st == 0xFF) {
            uint8_t meta = seq->data[seq->cur_pos++];
            if (meta == 0x2F) {
                /* End of track */
                if (seq->loop_count == SSPLAY_INFINITY || seq->loops_done + 1 < seq->loop_count) {
                    if (seq->loop_count != SSPLAY_INFINITY) seq->loops_done++;
                    seq->cur_pos = seq->loop_start_pos;
                    seq->running_status = seq->loop_start_running;
                } else {
                    seq_keyoff_all((short)(seq - sSeqs));
                    seq->state = SS_STOP;
                    break;
                }
            } else {
                uint8_t len = seq->data[seq->cur_pos++];
                if (meta == 0x51 && len == 3) {
                    seq->tempo_us = read_be24(seq->data + seq->cur_pos);
                }
                seq->cur_pos += len;
            }
        } else {
            uint8_t hi = st & 0xF0;
            uint8_t ch = st & 0x0F;
            short seq_idx = (short)(seq - sSeqs);

            if (hi == 0x90) {
                uint8_t note = seq->data[seq->cur_pos++];
                uint8_t vel = seq->data[seq->cur_pos++];
                if (vel == 0) {
                    int limit = (sReservedVoices < SPU_NUM_VOICES) ? sReservedVoices : SPU_NUM_VOICES;
                    for (int i = 0; i < limit; i++) {
                        if (sVoices[i].active && sVoices[i].owner_seq == seq_idx &&
                            sVoices[i].owner_ch == (int8_t)ch && sVoices[i].owner_note == (int16_t)note) {
                            voice_key_off(i);
                        }
                    }
                } else if (seq->vab_id >= 0 && seq->vab_id < MAX_VABS && sVabs[seq->vab_id].open) {
                    VabBank *vab = &sVabs[seq->vab_id];
                    uint8_t prog = seq->ch_prog[ch];
                    if (prog < MAX_VAB_PROGS) {
                        uint8_t nt = vab->progs[prog].tones;
                        if (nt > MAX_VAB_TONES) nt = MAX_VAB_TONES;
                        int32_t ch_pl, ch_pr;
                        calc_pan_scales(seq->ch_pan[ch], &ch_pl, &ch_pr);
                        double base_v = ((double)vel / 127.0) * ((double)seq->ch_vol[ch] / 127.0);
                        short vl = (short)(base_v * ((double)ch_pl / 127.0) * (double)seq->vol_l);
                        short vr = (short)(base_v * ((double)ch_pr / 127.0) * (double)seq->vol_r);
                        for (uint8_t t = 0; t < nt; t++) {
                            const VabTone *vt = &vab->tones[prog][t];
                            if (note >= vt->min_note && note <= vt->max_note) {
                                trigger_vab_tone(seq->vab_id, prog, t, note, 0, vl, vr,
                                                 (int8_t)seq_idx, (int8_t)ch);
                            }
                        }
                    }
                }
            } else if (hi == 0x80) {
                uint8_t note = seq->data[seq->cur_pos++];
                seq->cur_pos++; /* vel */
                int limit = (sReservedVoices < SPU_NUM_VOICES) ? sReservedVoices : SPU_NUM_VOICES;
                for (int i = 0; i < limit; i++) {
                    if (sVoices[i].active && sVoices[i].owner_seq == seq_idx &&
                        sVoices[i].owner_ch == (int8_t)ch && sVoices[i].owner_note == (int16_t)note) {
                        voice_key_off(i);
                    }
                }
            } else if (hi == 0xC0) {
                seq->ch_prog[ch] = seq->data[seq->cur_pos++];
            } else if (hi == 0xD0) {
                seq->cur_pos++;
            } else if (hi == 0xB0) {
                uint8_t cc = seq->data[seq->cur_pos++];
                uint8_t val = seq->data[seq->cur_pos++];
                if (cc == 7) {
                    seq->ch_vol[ch] = val;
                } else if (cc == 10) {
                    seq->ch_pan[ch] = val;
                } else if (cc == 99) {
                    seq->last_nrpn_msb[ch] = val;
                    if (val == 30) {
                        /* PS1 SEQ loop end */
                        if (seq->loop_count == SSPLAY_INFINITY || seq->loops_done + 1 < seq->loop_count) {
                            if (seq->loop_count != SSPLAY_INFINITY) seq->loops_done++;
                            seq->cur_pos = seq->loop_start_pos;
                            seq->running_status = seq->loop_start_running;
                        }
                    }
                } else if (cc == 6) {
                    if (seq->last_nrpn_msb[ch] == 20) {
                        seq->loop_start_pos = seq->cur_pos;
                        seq->loop_start_running = seq->running_status;
                    }
                }
            } else if (hi == 0xA0 || hi == 0xE0) {
                seq->cur_pos += 2;
            }
        }

        if (seq->state == SS_PLAY) {
            seq->next_delta_ticks = seq_read_vlq(seq);
        }
    }
}

/* =========================================================================
 * Software 44100 Hz Mixer (Caller holds sAudioLock)
 * ========================================================================= */

static void xa_mix_sample(int16_t *out_l, int16_t *out_r)
{
    if (sXaQueueCount == 0) {
        *out_l = 0;
        *out_r = 0;
        if (sXaActive) {
            /* Advance reported LBA at 150 sectors/sec if stream hit EOF */
            sXaIdleSamples++;
            if (sXaIdleSamples >= 294) { /* 44100 / 150 = 294 samples per disc sector */
                sXaIdleSamples -= 294;
                sXaReportedLba++;
            }
        }
        return;
    }

    sXaIdleSamples = 0;
    XaSectorSlot *slot = &sXaQueue[sXaQueueHead];

    if (!sXaHasSample) {
        sXaCurFrame = 0;
        sXaPhaseNum = 0;
        sXaPrevL = slot->pcm[0];
        sXaPrevR = slot->pcm[1];
        if (slot->frame_count > 1) {
            sXaNextL = slot->pcm[2];
            sXaNextR = slot->pcm[3];
            sXaCurFrame = 1;
        } else {
            sXaNextL = sXaPrevL;
            sXaNextR = sXaPrevR;
        }
        sXaHasSample = true;
    }

    int32_t frac = (int32_t)((sXaPhaseNum << 15) / PAL_SAMPLE_RATE);
    int32_t sl = sXaPrevL + (((int32_t)(sXaNextL - sXaPrevL) * frac) >> 15);
    int32_t sr = sXaPrevR + (((int32_t)(sXaNextR - sXaPrevR) * frac) >> 15);
    *out_l = (int16_t)sl;
    *out_r = (int16_t)sr;

    /* Update reported LBA smoothly within current 32-sector channel span */
    if (slot->frame_count > 0) {
        sXaReportedLba = slot->lba + (sXaCurFrame * 32) / slot->frame_count;
    }

    sXaPhaseNum += (uint32_t)slot->sample_rate;
    while (sXaPhaseNum >= PAL_SAMPLE_RATE) {
        sXaPhaseNum -= PAL_SAMPLE_RATE;
        sXaPrevL = sXaNextL;
        sXaPrevR = sXaNextR;
        sXaCurFrame++;
        if (sXaCurFrame >= slot->frame_count) {
            sXaQueueHead = (sXaQueueHead + 1) % XA_QUEUE_CAP;
            sXaQueueCount--;
            sXaCurFrame = 0;
            if (sXaQueueCount == 0) {
                sXaNextL = 0;
                sXaNextR = 0;
                sXaHasSample = false;
                break;
            }
            slot = &sXaQueue[sXaQueueHead];
            sXaReportedLba = slot->lba;
        }
        sXaNextL = slot->pcm[sXaCurFrame * 2];
        sXaNextR = slot->pcm[sXaCurFrame * 2 + 1];
    }
}

static void mix_audio_frames(int16_t *out, int nframes)
{
    int pos = 0;
    while (pos < nframes) {
        int chunk = nframes - pos;
        if (chunk > MIX_SUBBLOCK) chunk = MIX_SUBBLOCK;

        if (sSsStarted) {
            for (int s = 0; s < MAX_SEQS; s++) {
                if (sSeqs[s].open && sSeqs[s].state == SS_PLAY) {
                    seq_step_subblock(&sSeqs[s], chunk);
                }
            }
        }

        for (int f = 0; f < chunk; f++) {
            int32_t acc_l = 0;
            int32_t acc_r = 0;
            int32_t rev_in_l = 0;
            int32_t rev_in_r = 0;

            for (int vi = 0; vi < SPU_NUM_VOICES; vi++) {
                SpuVoice *v = &sVoices[vi];
                if (!v->active) continue;

                voice_step_adsr(v);
                if (!v->active) continue;

                uint32_t frac = (v->phase_fp >> 1) & 0x7FFF;
                int32_t samp = v->cur_sample +
                               (((int32_t)(v->next_sample - v->cur_sample) * (int32_t)frac) >> 15);

                int32_t env_samp = (samp * v->env_level) >> 15;
                int32_t vl = (env_samp * v->vol_l) >> 14;
                int32_t vr = (env_samp * v->vol_r) >> 14;

                acc_l += vl;
                acc_r += vr;
                if (v->reverb) {
                    rev_in_l += vl;
                    rev_in_r += vr;
                }

                v->phase_fp += ((uint32_t)v->pitch << 4);
                while (v->phase_fp >= 0x10000u) {
                    v->phase_fp -= 0x10000u;
                    v->cur_sample = v->next_sample;
                    v->next_sample = voice_next_sample(v);
                    if (!v->active) break;
                }
            }

            if (sReverbOn && (sReverbDepthL > 0 || sReverbDepthR > 0)) {
                int tap1 = (sReverbPos - 1323) & (REVERB_BUF_LEN - 1);
                int tap2 = (sReverbPos - 2941) & (REVERB_BUF_LEN - 1);
                int32_t wet_l = (sReverbBufL[tap1] + sReverbBufR[tap2]) >> 1;
                int32_t wet_r = (sReverbBufR[tap1] + sReverbBufL[tap2]) >> 1;
                sReverbBufL[sReverbPos] = clamp_s16(rev_in_l + ((wet_l * 3) >> 3));
                sReverbBufR[sReverbPos] = clamp_s16(rev_in_r + ((wet_r * 3) >> 3));
                sReverbPos = (sReverbPos + 1) & (REVERB_BUF_LEN - 1);

                acc_l += (wet_l * sReverbDepthL) >> 7;
                acc_r += (wet_r * sReverbDepthR) >> 7;
            }

            /* Apply SPU master volume */
            acc_l = (acc_l * sSpuMVolL) >> 14;
            acc_r = (acc_r * sSpuMVolR) >> 14;

            /* CD-XA decode & mix */
            int16_t cd_l = 0, cd_r = 0;
            xa_mix_sample(&cd_l, &cd_r);

            if (sSpuCdMix) {
                int32_t cd_scaled_l = ((int32_t)cd_l * sSpuCdVolL) >> 14;
                int32_t cd_scaled_r = ((int32_t)cd_r * sSpuCdVolR) >> 14;

                sCdDecodeL[sCdDecodeWritePos] = (int16_t)clamp_s16(cd_scaled_l);
                sCdDecodeR[sCdDecodeWritePos] = (int16_t)clamp_s16(cd_scaled_r);
                sCdDecodeWritePos = (sCdDecodeWritePos + 1) & 0x1FF;

                if (sSpuIrqEnabled) {
                    int target_pos = (sSpuIrqAddr >= 0x200) ? 0 : 256;
                    if (sCdDecodeWritePos == target_pos) {
                        sPendingSpuIrq = true;
                    }
                }

                acc_l += cd_scaled_l;
                acc_r += cd_scaled_r;
            }

            int idx = (pos + f) * 2;
            out[idx]     = clamp_s16(acc_l);
            out[idx + 1] = clamp_s16(acc_r);
        }

        pos += chunk;
    }
}

/* =========================================================================
 * PAL Hooks Called by pal_cd.c
 * ========================================================================= */

void pal_audio_xa_start(int start_lba)
{
    ensure_audio_init();
    LightLock_Lock(&sAudioLock);
    sXaQueueHead = 0;
    sXaQueueTail = 0;
    sXaQueueCount = 0;
    sXaOldL = sXaOlderL = 0;
    sXaOldR = sXaOlderR = 0;
    sXaCurFrame = 0;
    sXaPhaseNum = 0;
    sXaPrevL = sXaPrevR = 0;
    sXaNextL = sXaNextR = 0;
    sXaHasSample = false;
    sXaActive = true;
    sXaReportedLba = start_lba;
    sXaIdleSamples = 0;
    LightLock_Unlock(&sAudioLock);
}

void pal_audio_xa_stop(void)
{
    if (!sAudioInited) return;
    LightLock_Lock(&sAudioLock);
    sXaActive = false;
    sXaQueueHead = 0;
    sXaQueueTail = 0;
    sXaQueueCount = 0;
    sXaHasSample = false;
    LightLock_Unlock(&sAudioLock);
}

int pal_audio_xa_need_sectors(void)
{
    if (!sAudioInited || !sXaActive) return 0;
#ifdef TEST_HW_LOG
    u64 t0 = svcGetSystemTick();
#endif
    LightLock_Lock(&sAudioLock);
#ifdef TEST_HW_LOG
    u64 t1 = svcGetSystemTick();
    if ((double)(t1 - t0) > 20.0 * CPU_TICKS_PER_MSEC) {
        extern void pal_hw_log(const char *fmt, ...);
        pal_hw_log("[HW] SLOW sAudioLock need_sec=%.1fms\n", (double)(t1 - t0) / CPU_TICKS_PER_MSEC);
    }
#endif
    int need = (sXaQueueCount < 8) ? (8 - sXaQueueCount) : 0;
    LightLock_Unlock(&sAudioLock);
    return need;
}

void pal_audio_xa_feed_sector(const u_char *raw2352, int lba)
{
    if (!raw2352) return;
    ensure_audio_init();
#ifdef TEST_HW_LOG
    u64 t0 = svcGetSystemTick();
#endif
    LightLock_Lock(&sAudioLock);
#ifdef TEST_HW_LOG
    u64 t1 = svcGetSystemTick();
    if ((double)(t1 - t0) > 20.0 * CPU_TICKS_PER_MSEC) {
        extern void pal_hw_log(const char *fmt, ...);
        pal_hw_log("[HW] SLOW sAudioLock feed_sec=%.1fms\n", (double)(t1 - t0) / CPU_TICKS_PER_MSEC);
    }
#endif
    if (sXaQueueCount < XA_QUEUE_CAP) {
        XaSectorSlot *slot = &sXaQueue[sXaQueueTail];
        xa_decode_sector(raw2352, lba, slot);
        sXaQueueTail = (sXaQueueTail + 1) % XA_QUEUE_CAP;
        sXaQueueCount++;
    }
    LightLock_Unlock(&sAudioLock);
}

int pal_audio_xa_get_lba(int fallback_lba)
{
    if (!sAudioInited) return fallback_lba;
#ifdef TEST_HW_LOG
    u64 t0 = svcGetSystemTick();
#endif
    LightLock_Lock(&sAudioLock);
#ifdef TEST_HW_LOG
    u64 t1 = svcGetSystemTick();
    if ((double)(t1 - t0) > 20.0 * CPU_TICKS_PER_MSEC) {
        extern void pal_hw_log(const char *fmt, ...);
        pal_hw_log("[HW] SLOW sAudioLock get_lba=%.1fms\n", (double)(t1 - t0) / CPU_TICKS_PER_MSEC);
    }
#endif
    int lba = sXaActive ? sXaReportedLba : fallback_lba;
    LightLock_Unlock(&sAudioLock);
    return lba;
}

void pal_audio_pump(void)
{
    if (!sAudioInited) return;

    /* Refill any completed NDSP buffers if callback missed one (non-blocking) */
    refill_wavebufs(true);

    /* Safely fire pending SPU IRQ callback on main thread */
    if (sPendingSpuIrq) {
        sPendingSpuIrq = false;
        void (*cb)(void) = sSpuIrqCb;
        if (sSpuIrqEnabled && cb) {
            cb();
        }
    }
}

/* =========================================================================
 * LIBSND Implementation
 * ========================================================================= */

void SsInit(void)
{
    ensure_audio_init();
}

void SsInitHot(void)
{
    ensure_audio_init();
}

void SsStart(void)
{
    ensure_audio_init();
    LightLock_Lock(&sAudioLock);
    sSsStarted = true;
    LightLock_Unlock(&sAudioLock);
}

void SsStart2(void)
{
    SsStart();
}

void SsEnd(void)
{
    if (!sAudioInited) return;
    LightLock_Lock(&sAudioLock);
    sSsStarted = false;
    for (int i = 0; i < MAX_SEQS; i++) {
        if (sSeqs[i].open) {
            sSeqs[i].state = SS_STOP;
            seq_keyoff_all((short)i);
        }
    }
    LightLock_Unlock(&sAudioLock);
}

void SsQuit(void)
{
    SsEnd();
}

void SsSetTableSize(char *table, short s_max, short t_max)
{
    (void)table;
    (void)s_max;
    (void)t_max;
}

void SsSetTickMode(long tick_mode)
{
    (void)tick_mode;
}

void SsSetMVol(short voll, short volr)
{
    ensure_audio_init();
    if (voll < 0) voll = 0;
    if (voll > 127) voll = 127;
    if (volr < 0) volr = 0;
    if (volr > 127) volr = 127;

    LightLock_Lock(&sAudioLock);
    sSpuMVolL = (voll * 0x3FFF) / 127;
    sSpuMVolR = (volr * 0x3FFF) / 127;
    LightLock_Unlock(&sAudioLock);
}

void SsSetSerialAttr(char s_num, char attr, char mode)
{
    (void)s_num;
    (void)attr;
    (void)mode;
}

void SsSetSerialVol(char s_num, short voll, short volr)
{
    (void)s_num;
    (void)voll;
    (void)volr;
}

void SsSetMono(void) {}
void SsSetStereo(void) {}

void SsSeqCalledTbyT(void)
{
    /* Sequencer advances sample-accurately inside NDSP audio callback */
}

short SsVabOpenHead(u_char *addr, short vabid)
{
    ensure_audio_init();
    if (!addr) return -1;
    if (memcmp(addr, "pBAV", 4) != 0) return -1;

    LightLock_Lock(&sAudioLock);

    short slot = vabid;
    if (slot < 0) {
        for (short i = 0; i < MAX_VABS; i++) {
            if (!sVabs[i].open) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0 || slot >= MAX_VABS) {
        LightLock_Unlock(&sAudioLock);
        return -1;
    }

    VabBank *vab = &sVabs[slot];
    if (vab->open && vab->spu_base >= SPU_ALLOC_BASE) {
        spu_free_internal(vab->spu_base);
    }
    memset(vab, 0, sizeof(*vab));

    uint16_t num_progs = read_le16(addr + 0x12);
    uint16_t num_tones = read_le16(addr + 0x14);
    uint16_t num_vags  = read_le16(addr + 0x16);
    if (num_progs > MAX_VAB_PROGS) num_progs = MAX_VAB_PROGS;

    vab->open = true;
    vab->num_progs = num_progs;
    vab->num_tones = num_tones;
    vab->num_vags  = num_vags;
    vab->mvol = addr[0x18];
    vab->pan  = addr[0x19];

    /* 128 program headers at offset 0x20 (16 bytes each) */
    const uint8_t *p_ptr = addr + 0x20;
    for (int p = 0; p < MAX_VAB_PROGS; p++) {
        vab->progs[p].tones = p_ptr[p * 16 + 0];
        vab->progs[p].mvol  = p_ptr[p * 16 + 1];
        vab->progs[p].mpan  = p_ptr[p * 16 + 4];
        vab->progs[p].mode  = p_ptr[p * 16 + 3];
    }

    /* num_progs * 16 tone headers at offset 0x820 (32 bytes each) */
    const uint8_t *t_ptr = addr + 0x820;
    for (int p = 0; p < num_progs; p++) {
        for (int t = 0; t < MAX_VAB_TONES; t++) {
            const uint8_t *tp = t_ptr + (p * MAX_VAB_TONES + t) * 32;
            VabTone *vt = &vab->tones[p][t];
            vt->prior    = tp[0];
            vt->mode     = tp[1];
            vt->vol      = tp[2];
            vt->pan      = tp[3];
            vt->center   = tp[4];
            vt->shift    = tp[5];
            vt->min_note = tp[6];
            vt->max_note = tp[7];
            vt->adsr1    = read_le16(tp + 16);
            vt->adsr2    = read_le16(tp + 18);
            vt->prog     = read_le16(tp + 20);
            vt->vag      = read_le16(tp + 22);
        }
    }

    /* 256 u16 VAG size entries (in units of 8 bytes) after tone tables */
    const uint8_t *v_ptr = t_ptr + (size_t)num_progs * MAX_VAB_TONES * 32;
    uint32_t total = 0;
    for (int i = 0; i < MAX_VAB_VAGS; i++) {
        uint32_t sz = (uint32_t)read_le16(v_ptr + i * 2) * 8u;
        vab->vag_sizes[i] = sz;
        total += sz;
    }
    vab->total_vag_size = total;

    LightLock_Unlock(&sAudioLock);
    return slot;
}

short SsVabTransBody(u_char *addr, short vabid)
{
    if (!addr || vabid < 0 || vabid >= MAX_VABS) return -1;

    LightLock_Lock(&sAudioLock);
    VabBank *vab = &sVabs[vabid];
    if (!vab->open) {
        LightLock_Unlock(&sAudioLock);
        return -1;
    }

    if (vab->spu_base >= SPU_ALLOC_BASE) {
        spu_free_internal(vab->spu_base);
        vab->spu_base = 0;
    }

    uint32_t total = vab->total_vag_size;
    if (total > 0) {
        uint32_t base = spu_alloc_internal(total);
        if (base < SPU_ALLOC_BASE || base + total > SPU_RAM_SIZE) {
            LightLock_Unlock(&sAudioLock);
            return -1;
        }
        memcpy(sSpuRam + base, addr, total);
        vab->spu_base = base;

        uint32_t off = 0;
        for (int i = 0; i < MAX_VAB_VAGS; i++) {
            vab->vag_spu_addr[i] = (vab->vag_sizes[i] > 0) ? (base + off) : 0;
            off += vab->vag_sizes[i];
        }
    }
    vab->body_loaded = true;
    LightLock_Unlock(&sAudioLock);
    return vabid;
}

short SsVabTransCompleted(short flag)
{
    (void)flag;
    return 1;
}

void SsVabClose(short vabid)
{
    if (vabid < 0 || vabid >= MAX_VABS) return;
    LightLock_Lock(&sAudioLock);
    VabBank *vab = &sVabs[vabid];
    if (vab->open) {
        for (int i = 0; i < SPU_NUM_VOICES; i++) {
            if (sVoices[i].active && sVoices[i].owner_vab == vabid) {
                sVoices[i].active = false;
                sVoices[i].adsr_phase = ADSR_OFF;
            }
        }
        if (vab->spu_base >= SPU_ALLOC_BASE) {
            spu_free_internal(vab->spu_base);
        }
        memset(vab, 0, sizeof(*vab));
    }
    LightLock_Unlock(&sAudioLock);
}

short SsSeqOpen(u_long *addr, short vab_id)
{
    ensure_audio_init();
    if (!addr) return -1;
    const uint8_t *p = (const uint8_t *)addr;
    if (memcmp(p, "pQES", 4) != 0) return -1;

    LightLock_Lock(&sAudioLock);
    short slot = -1;
    for (short i = 0; i < MAX_SEQS; i++) {
        if (!sSeqs[i].open) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        LightLock_Unlock(&sAudioLock);
        return -1;
    }

    SeqPlayer *seq = &sSeqs[slot];
    memset(seq, 0, sizeof(*seq));
    seq->open = true;
    seq->state = SS_STOP;
    seq->vab_id = vab_id;
    seq->data = p;
    seq->data_offset = 15;
    seq->cur_pos = 15;
    seq->loop_start_pos = 15;
    seq->ppqn = read_be16(p + 8);
    if (seq->ppqn == 0) seq->ppqn = 480;
    seq->tempo_us = read_be24(p + 10);
    if (seq->tempo_us == 0) seq->tempo_us = 500000;
    seq->vol_l = 127;
    seq->vol_r = 127;
    for (int ch = 0; ch < SEQ_MAX_MIDI_CH; ch++) {
        seq->ch_vol[ch] = 127;
        seq->ch_pan[ch] = 64;
    }

    LightLock_Unlock(&sAudioLock);
    return slot;
}

void SsSeqClose(short seq_access_num)
{
    if (seq_access_num < 0 || seq_access_num >= MAX_SEQS) return;
    LightLock_Lock(&sAudioLock);
    if (sSeqs[seq_access_num].open) {
        seq_keyoff_all(seq_access_num);
        memset(&sSeqs[seq_access_num], 0, sizeof(SeqPlayer));
    }
    LightLock_Unlock(&sAudioLock);
}

void SsSeqPlay(short seq_access_num, char play_mode, short l_count)
{
    if (seq_access_num < 0 || seq_access_num >= MAX_SEQS) return;
    LightLock_Lock(&sAudioLock);
    SeqPlayer *seq = &sSeqs[seq_access_num];
    if (seq->open && play_mode == SSPLAY_PLAY) {
        seq_keyoff_all(seq_access_num);
        seq->cur_pos = seq->data_offset;
        seq->loop_start_pos = seq->data_offset;
        seq->running_status = 0;
        seq->loop_start_running = 0;
        seq->tempo_us = read_be24(seq->data + 10);
        if (seq->tempo_us == 0) seq->tempo_us = 500000;
        seq->tick_accum = 0.0;
        seq->loop_count = l_count;
        seq->loops_done = 0;
        seq->fade_samples_total = 0;
        for (int ch = 0; ch < SEQ_MAX_MIDI_CH; ch++) {
            seq->ch_prog[ch] = 0;
            seq->ch_vol[ch] = 127;
            seq->ch_pan[ch] = 64;
            seq->last_nrpn_msb[ch] = 0;
        }
        seq->next_delta_ticks = seq_read_vlq(seq);
        seq->state = SS_PLAY;
    }
    LightLock_Unlock(&sAudioLock);
}

void SsSeqStop(short seq_access_num)
{
    if (seq_access_num < 0 || seq_access_num >= MAX_SEQS) return;
    LightLock_Lock(&sAudioLock);
    if (sSeqs[seq_access_num].open) {
        sSeqs[seq_access_num].state = SS_STOP;
        seq_keyoff_all(seq_access_num);
    }
    LightLock_Unlock(&sAudioLock);
}

void SsSeqPause(short seq_access_num)
{
    if (seq_access_num < 0 || seq_access_num >= MAX_SEQS) return;
    LightLock_Lock(&sAudioLock);
    if (sSeqs[seq_access_num].open && sSeqs[seq_access_num].state == SS_PLAY) {
        sSeqs[seq_access_num].state = SS_PAUSE;
        seq_keyoff_all(seq_access_num);
    }
    LightLock_Unlock(&sAudioLock);
}

void SsSeqReplay(short seq_access_num)
{
    if (seq_access_num < 0 || seq_access_num >= MAX_SEQS) return;
    LightLock_Lock(&sAudioLock);
    if (sSeqs[seq_access_num].open && sSeqs[seq_access_num].state == SS_PAUSE) {
        sSeqs[seq_access_num].state = SS_PLAY;
    }
    LightLock_Unlock(&sAudioLock);
}

void SsSeqSetVol(short seq_access_num, short voll, short volr)
{
    if (seq_access_num < 0 || seq_access_num >= MAX_SEQS) return;
    if (voll < 0) voll = 0;
    if (voll > 127) voll = 127;
    if (volr < 0) volr = 0;
    if (volr > 127) volr = 127;

    LightLock_Lock(&sAudioLock);
    if (sSeqs[seq_access_num].open) {
        sSeqs[seq_access_num].vol_l = voll;
        sSeqs[seq_access_num].vol_r = volr;
        sSeqs[seq_access_num].fade_samples_total = 0;
    }
    LightLock_Unlock(&sAudioLock);
}

void SsSeqSetCrescendo(short seq_access_num, short vol, long v_time)
{
    if (seq_access_num < 0 || seq_access_num >= MAX_SEQS) return;
    LightLock_Lock(&sAudioLock);
    SeqPlayer *seq = &sSeqs[seq_access_num];
    if (seq->open) {
        int16_t tl = (int16_t)(seq->vol_l + vol);
        int16_t tr = (int16_t)(seq->vol_r + vol);
        if (tl > 127) tl = 127;
        if (tr > 127) tr = 127;
        if (v_time <= 0) {
            seq->vol_l = tl;
            seq->vol_r = tr;
            seq->fade_samples_total = 0;
        } else {
            seq->fade_start_l = seq->vol_l;
            seq->fade_start_r = seq->vol_r;
            seq->fade_target_l = tl;
            seq->fade_target_r = tr;
            seq->fade_samples_done = 0;
            seq->fade_samples_total = (uint32_t)(((int64_t)v_time * PAL_SAMPLE_RATE) / 240);
        }
    }
    LightLock_Unlock(&sAudioLock);
}

void SsSeqSetDecrescendo(short seq_access_num, short vol, long v_time)
{
    if (seq_access_num < 0 || seq_access_num >= MAX_SEQS) return;
    LightLock_Lock(&sAudioLock);
    SeqPlayer *seq = &sSeqs[seq_access_num];
    if (seq->open) {
        int16_t tl = (int16_t)(seq->vol_l - vol);
        int16_t tr = (int16_t)(seq->vol_r - vol);
        if (tl < 0) tl = 0;
        if (tr < 0) tr = 0;
        if (v_time <= 0) {
            seq->vol_l = tl;
            seq->vol_r = tr;
            seq->fade_samples_total = 0;
        } else {
            seq->fade_start_l = seq->vol_l;
            seq->fade_start_r = seq->vol_r;
            seq->fade_target_l = tl;
            seq->fade_target_r = tr;
            seq->fade_samples_done = 0;
            seq->fade_samples_total = (uint32_t)(((int64_t)v_time * PAL_SAMPLE_RATE) / 240);
        }
    }
    LightLock_Unlock(&sAudioLock);
}

char SsSetReservedVoice(char voices)
{
    if (voices < 1) voices = 1;
    if (voices > SPU_NUM_VOICES) voices = SPU_NUM_VOICES;
    LightLock_Lock(&sAudioLock);
    sReservedVoices = (int)(unsigned char)voices;
    LightLock_Unlock(&sAudioLock);
    return (char)sReservedVoices;
}

long SsUtKeyOn(short vab_id, short prog, short tone, short note, short fine, short voll, short volr)
{
    ensure_audio_init();
    LightLock_Lock(&sAudioLock);
    int vidx = trigger_vab_tone(vab_id, prog, tone, note, fine, voll, volr, -1, -1);
    LightLock_Unlock(&sAudioLock);
    return (long)vidx;
}

short SsUtKeyOff(short voice, short vab_id, short prog, short tone, short note)
{
    (void)vab_id;
    (void)prog;
    (void)tone;
    (void)note;
    if (!sAudioInited || voice < 0 || voice >= SPU_NUM_VOICES) return -1;
    LightLock_Lock(&sAudioLock);
    voice_key_off(voice);
    LightLock_Unlock(&sAudioLock);
    return 0;
}

short SsUtKeyOffV(short voice)
{
    if (!sAudioInited || voice < 0 || voice >= SPU_NUM_VOICES) return -1;
    LightLock_Lock(&sAudioLock);
    voice_key_off(voice);
    LightLock_Unlock(&sAudioLock);
    return 0;
}

short SsUtAllKeyOff(short mode)
{
    (void)mode;
    if (!sAudioInited) return 0;
    LightLock_Lock(&sAudioLock);
    for (int i = 0; i < SPU_NUM_VOICES; i++) {
        voice_key_off(i);
    }
    LightLock_Unlock(&sAudioLock);
    return 0;
}

void SsUtReverbOn(void)
{
    ensure_audio_init();
    LightLock_Lock(&sAudioLock);
    sReverbOn = true;
    LightLock_Unlock(&sAudioLock);
}

void SsUtSetReverbDepth(short ldepth, short rdepth)
{
    ensure_audio_init();
    if (ldepth < 0) ldepth = 0;
    if (ldepth > 127) ldepth = 127;
    if (rdepth < 0) rdepth = 0;
    if (rdepth > 127) rdepth = 127;
    LightLock_Lock(&sAudioLock);
    sReverbDepthL = ldepth;
    sReverbDepthR = rdepth;
    LightLock_Unlock(&sAudioLock);
}

short SsUtSetReverbType(short type)
{
    return type;
}

/* =========================================================================
 * LIBSPU Implementation
 * ========================================================================= */

void SpuInit(void)
{
    ensure_audio_init();
}

void SpuQuit(void)
{
    SsEnd();
}

long SpuSetTransferMode(long mode)
{
    long prev = sSpuTransMode;
    sSpuTransMode = mode;
    return prev;
}

u_long SpuSetTransferStartAddr(u_long addr)
{
    ensure_audio_init();
    if (addr >= SPU_RAM_SIZE) addr = SPU_ALLOC_BASE;
    sSpuTransAddr = (uint32_t)addr;
    return addr;
}

u_long SpuWrite(u_char *addr, u_long size)
{
    ensure_audio_init();
    if (!addr || size == 0) return 0;

    LightLock_Lock(&sAudioLock);
    uint32_t dst = sSpuTransAddr;
    uint32_t len = (uint32_t)size;
    if (dst < SPU_RAM_SIZE) {
        if (dst + len > SPU_RAM_SIZE) {
            len = SPU_RAM_SIZE - dst;
        }
        memcpy(sSpuRam + dst, addr, len);
        sSpuTransAddr = dst + len;
    } else {
        len = 0;
    }
    LightLock_Unlock(&sAudioLock);
    return len;
}

long SpuIsTransferCompleted(long flag)
{
    (void)flag;
    return 1;
}

static int32_t spu_clamp_vol(short v)
{
    int32_t av = (v < 0) ? -((int32_t)v) : (int32_t)v;
    if (av > 0x3FFF) av = 0x3FFF;
    return (v < 0) ? -av : av;
}

void SpuSetCommonAttr(SpuCommonAttr *attr)
{
    ensure_audio_init();
    if (!attr) return;
    u_long mask = attr->mask;
    if (mask == 0) {
        mask = SPU_COMMON_MVOLL | SPU_COMMON_MVOLR |
               SPU_COMMON_CDVOLL | SPU_COMMON_CDVOLR | SPU_COMMON_CDMIX;
    }

    LightLock_Lock(&sAudioLock);
    if (mask & SPU_COMMON_MVOLL)  sSpuMVolL  = spu_clamp_vol(attr->mvol.left);
    if (mask & SPU_COMMON_MVOLR)  sSpuMVolR  = spu_clamp_vol(attr->mvol.right);
    if (mask & SPU_COMMON_CDVOLL) sSpuCdVolL = spu_clamp_vol(attr->cd.volume.left);
    if (mask & SPU_COMMON_CDVOLR) sSpuCdVolR = spu_clamp_vol(attr->cd.volume.right);
    if (mask & SPU_COMMON_CDMIX)  sSpuCdMix  = (attr->cd.mix == SPU_ON);
    LightLock_Unlock(&sAudioLock);
}

void SpuSetVoiceAttr(SpuVoiceAttr *arg)
{
    ensure_audio_init();
    if (!arg) return;
    u_long mask = arg->mask;
    if (mask == 0) {
        mask = SPU_VOICE_VOLL | SPU_VOICE_VOLR | SPU_VOICE_PITCH | SPU_VOICE_WDSA |
               SPU_VOICE_ADSR_AMODE | SPU_VOICE_ADSR_SMODE | SPU_VOICE_ADSR_RMODE |
               SPU_VOICE_ADSR_AR | SPU_VOICE_ADSR_DR | SPU_VOICE_ADSR_SR |
               SPU_VOICE_ADSR_RR | SPU_VOICE_ADSR_SL;
    }

    LightLock_Lock(&sAudioLock);
    for (int i = 0; i < SPU_NUM_VOICES; i++) {
        if (!(arg->voice & (1u << i))) continue;
        SpuVoice *v = &sVoices[i];

        if (mask & SPU_VOICE_VOLL)  v->vol_l = (int16_t)spu_clamp_vol(arg->volume.left);
        if (mask & SPU_VOICE_VOLR)  v->vol_r = (int16_t)spu_clamp_vol(arg->volume.right);
        if (mask & SPU_VOICE_PITCH) v->pitch = arg->pitch;
        if (mask & SPU_VOICE_WDSA)  v->start_addr = (uint32_t)arg->addr;
        if (mask & SPU_VOICE_ADSR_AMODE) v->a_exp = (arg->a_mode == 3);
        if (mask & SPU_VOICE_ADSR_SMODE) {
            v->s_dec = (arg->s_mode >= 5);
            v->s_exp = (arg->s_mode == 3 || arg->s_mode == 7);
        }
        if (mask & SPU_VOICE_ADSR_RMODE) v->r_exp = (arg->r_mode == 7);
        if (mask & SPU_VOICE_ADSR_AR) v->ar = (uint8_t)(arg->ar & 0x7F);
        if (mask & SPU_VOICE_ADSR_DR) v->dr = (uint8_t)(arg->dr & 0x0F);
        if (mask & SPU_VOICE_ADSR_SR) v->sr = (uint8_t)(arg->sr & 0x7F);
        if (mask & SPU_VOICE_ADSR_RR) v->rr = (uint8_t)(arg->rr & 0x1F);
        if (mask & SPU_VOICE_ADSR_SL) v->sl = (uint8_t)(arg->sl & 0x0F);
    }
    LightLock_Unlock(&sAudioLock);
}

void SpuSetKey(long on_off, u_long voice_bit)
{
    ensure_audio_init();
    LightLock_Lock(&sAudioLock);
    for (int i = 0; i < SPU_NUM_VOICES; i++) {
        if (!(voice_bit & (1u << i))) continue;
        if (on_off == SPU_ON) {
            sVoices[i].owner_seq = -1;
            sVoices[i].owner_vab = -1;
            voice_key_on(i);
        } else {
            voice_key_off(i);
        }
    }
    LightLock_Unlock(&sAudioLock);
}

void SpuSetKeyOnWithAttr(SpuVoiceAttr *attr)
{
    if (!attr) return;
    SpuSetVoiceAttr(attr);
    SpuSetKey(SPU_ON, attr->voice);
}

long SpuSetReverb(long on_off)
{
    ensure_audio_init();
    LightLock_Lock(&sAudioLock);
    sReverbOn = (on_off == SPU_ON);
    LightLock_Unlock(&sAudioLock);
    return on_off;
}

long SpuSetReverbModeParam(SpuReverbAttr *attr)
{
    (void)attr;
    return 0;
}

long SpuSetReverbDepth(SpuReverbAttr *attr)
{
    if (!attr) return -1;
    LightLock_Lock(&sAudioLock);
    sReverbDepthL = attr->depth.left >> 7;
    sReverbDepthR = attr->depth.right >> 7;
    LightLock_Unlock(&sAudioLock);
    return 0;
}

long SpuMalloc(long size)
{
    ensure_audio_init();
    if (size <= 0) return -1;
    LightLock_Lock(&sAudioLock);
    uint32_t addr = spu_alloc_internal((uint32_t)size);
    LightLock_Unlock(&sAudioLock);
    return (addr >= SPU_ALLOC_BASE) ? (long)addr : -1L;
}

void SpuFree(u_long addr)
{
    if (!sAudioInited) return;
    LightLock_Lock(&sAudioLock);
    spu_free_internal((uint32_t)addr);
    LightLock_Unlock(&sAudioLock);
}

long SpuInitMalloc(long num, char *top)
{
    (void)num;
    (void)top;
    ensure_audio_init();
    LightLock_Lock(&sAudioLock);
    spu_alloc_init();
    LightLock_Unlock(&sAudioLock);
    return 0;
}

long SpuReadDecodedData(SpuDecodedData *d_data, long flag)
{
    (void)flag;
    if (!d_data) return -1;

    LightLock_Lock(&sAudioLock);
    memcpy(d_data->cd_left, sCdDecodeL, sizeof(sCdDecodeL));
    memcpy(d_data->cd_right, sCdDecodeR, sizeof(sCdDecodeR));
    memset(d_data->voice1, 0, sizeof(d_data->voice1));
    memset(d_data->voice3, 0, sizeof(d_data->voice3));
    LightLock_Unlock(&sAudioLock);

    void (*tcb)(void) = sSpuTransferCb;
    if (tcb) {
        tcb();
    }
    return 0;
}

long SpuSetIRQ(long on_off)
{
    long prev = sSpuIrqEnabled ? SPU_ON : SPU_OFF;
    sSpuIrqEnabled = (on_off == SPU_ON);
    if (!sSpuIrqEnabled) {
        sPendingSpuIrq = false;
    }
    return prev;
}

u_long SpuSetIRQAddr(u_long addr)
{
    u_long prev = sSpuIrqAddr;
    sSpuIrqAddr = (uint32_t)addr;
    return prev;
}

void *SpuSetIRQCallback(void (*func)(void))
{
    void *prev = (void *)sSpuIrqCb;
    sSpuIrqCb = func;
    return prev;
}

void *SpuSetTransferCallback(void (*func)(void))
{
    void *prev = (void *)sSpuTransferCb;
    sSpuTransferCb = func;
    return prev;
}

/* =========================================================================
 * LIBPRESS EncSPU: 16-bit PCM -> PS1 SPU ADPCM
 * ========================================================================= */

long EncSPU(ENCSPUENV *env)
{
    if (!env || !env->src || !env->dest || env->size <= 0) {
        return ENCSPU_ENCODE_ERROR;
    }

    int total_samples = (int)(env->size / 2);
    if (total_samples <= 0) return ENCSPU_ENCODE_ERROR;

    int num_blocks = (total_samples + 27) / 28;
    int loop_block = -1;
    if (env->loop == ENCSPU_ENCODE_LOOP && env->loop_start >= 0) {
        loop_block = (int)(env->loop_start / 28);
        if (loop_block >= num_blocks) loop_block = num_blocks - 1;
    }

    const uint8_t *src_bytes = (const uint8_t *)env->src;
    uint8_t *dst = (uint8_t *)env->dest;
    bool swap = (env->byte_swap == ENCSPU_ENCODE_ENDIAN_BIG);

    int32_t old = 0;
    int32_t older = 0;

    for (int b = 0; b < num_blocks; b++) {
        int32_t in_pcm[28];
        for (int i = 0; i < 28; i++) {
            int sidx = b * 28 + i;
            if (sidx < total_samples) {
                uint8_t lo = src_bytes[sidx * 2];
                uint8_t hi = src_bytes[sidx * 2 + 1];
                int16_t val = swap ? (int16_t)(((uint16_t)lo << 8) | hi)
                                   : (int16_t)(((uint16_t)hi << 8) | lo);
                in_pcm[i] = val;
            } else {
                in_pcm[i] = 0;
            }
        }

        int best_f = 0;
        int best_shift = 12;
        int64_t best_err = INT64_MAX;
        int32_t best_old = old;
        int32_t best_older = older;
        uint8_t best_nibs[28] = {0};

        for (int f = 0; f < 5; f++) {
            int32_t f0 = kSpuAdpcmF0[f];
            int32_t f1 = kSpuAdpcmF1[f];

            /* Estimate ideal shift from unquantized residuals */
            int32_t est_s1 = old, est_s2 = older;
            int32_t max_abs = 0;
            for (int i = 0; i < 28; i++) {
                int32_t pred = (est_s1 * f0 + est_s2 * f1 + 32) >> 6;
                int32_t res = in_pcm[i] - pred;
                int32_t a = (res < 0) ? -res : res;
                if (a > max_abs) max_abs = a;
                est_s2 = est_s1;
                est_s1 = in_pcm[i];
            }

            int start_shift = 12;
            while (start_shift > 0 && (max_abs >> (12 - start_shift)) > 7) {
                start_shift--;
            }

            /* Try start_shift and start_shift - 1 for best closed-loop quantization */
            for (int s_try = 0; s_try < 2; s_try++) {
                int shift = start_shift - s_try;
                if (shift < 0) continue;

                int32_t s1 = old, s2 = older;
                int64_t err = 0;
                uint8_t nibs[28];
                int step_unit = 1 << (12 - shift);

                for (int i = 0; i < 28; i++) {
                    int32_t pred = (s1 * f0 + s2 * f1 + 32) >> 6;
                    int32_t res = in_pcm[i] - pred;
                    int32_t q;
                    if (res >= 0) {
                        q = (res + (step_unit >> 1)) >> (12 - shift);
                    } else {
                        q = -((-res + (step_unit >> 1)) >> (12 - shift));
                    }
                    if (q > 7) q = 7;
                    if (q < -8) q = -8;
                    nibs[i] = (uint8_t)(q & 0x0F);

                    int32_t delta = ((int16_t)((uint16_t)nibs[i] << 12)) >> shift;
                    int32_t dec = clamp_s16(delta + pred);
                    int64_t diff = (int64_t)in_pcm[i] - dec;
                    err += diff * diff;
                    s2 = s1;
                    s1 = dec;
                }

                if (err < best_err) {
                    best_err = err;
                    best_f = f;
                    best_shift = shift;
                    best_old = s1;
                    best_older = s2;
                    memcpy(best_nibs, nibs, sizeof(nibs));
                }
            }
        }

        old = best_old;
        older = best_older;

        uint8_t flags = 0;
        if (b == loop_block) flags |= 0x04;
        if (b == num_blocks - 1) {
            flags |= (env->loop == ENCSPU_ENCODE_LOOP) ? 0x03 : 0x01;
        }

        uint8_t *blk = dst + b * 16;
        blk[0] = (uint8_t)((best_f << 4) | best_shift);
        blk[1] = flags;
        for (int i = 0; i < 14; i++) {
            blk[2 + i] = (uint8_t)((best_nibs[i * 2] & 0x0F) | ((best_nibs[i * 2 + 1] & 0x0F) << 4));
        }
    }

    return (long)(num_blocks * 16);
}
