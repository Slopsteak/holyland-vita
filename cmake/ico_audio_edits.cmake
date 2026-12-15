# The port's edit to third_party/ico-audio, whose files stay as they are upstream (its UPSTREAM.md): an edited copy of
# spu2.c in the build's folder, compiled in its place. Only for 32-bit ARM (a PS Vita), where an idle SPU2 took 11 of
# each vblank's 16.7 ms.
#
# A voice that has ended goes on looping over its last block, and decodes it again every loop: in a game's first 40 seconds
# 95% of the silent voices' decodes had the block and the history of the decode before (measured 2026-12-13). A voice
# now keeps what its last decode read and the history it left; when the next one would read the same, its samples are
# in the voice's buffer already. Everything stays bit for bit the same, whatever wakes the voice (a key on, or a write to
# its envelope, ENVX). All zeros, a voice after a reset, is a decode too: a block of zeros gives zeros.
function(kf4_ico_audio_edits target)
    set(source ${CMAKE_SOURCE_DIR}/third_party/ico-audio/spu2.c)
    set(edited ${CMAKE_BINARY_DIR}/ico_audio/spu2.c)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${source})
    file(READ ${source} text)
    macro(edit from to)
        string(FIND "${text}" "${from}" first)
        string(FIND "${text}" "${from}" last REVERSE)
        if(first EQUAL -1 OR NOT first EQUAL last)
            message(FATAL_ERROR "cmake/ico_audio_edits.cmake: third_party/ico-audio/spu2.c changed: not there once: ${from}")
        endif()
        string(REPLACE "${from}" "${to}" text "${text}")
    endmacro()
    edit("    int flags;         /* flag byte of the current block */"
         "    int flags;         /* flag byte of the current block */
    uint32_t read[4];  /* the last decode's block, the history before it and after it (voice_decode) */
    adpcm_hist before;
    adpcm_hist after;")
    edit("static void voice_load_block(voice *v)
{"
         "/* adpcm_decode_block into the voice's buffer, unless the last one read the same */
static inline int voice_decode(voice *v, const uint8_t *block)
{
    uint32_t read[4];

    memcpy(read, block, sizeof read);
    if (((read[0] ^ v->read[0]) | (read[1] ^ v->read[1]) | (read[2] ^ v->read[2]) | (read[3] ^ v->read[3]) |
         (uint32_t)(v->hist.hist[0] ^ v->before.hist[0]) | (uint32_t)(v->hist.hist[1] ^ v->before.hist[1])) == 0) {
        v->hist = v->after;
        return block[1];
    }
    memcpy(v->read, read, sizeof read);
    v->before = v->hist;
    adpcm_decode_block(block, v->buf, &v->hist);
    v->after = v->hist;
    return block[1];
}

static void voice_load_block(voice *v)
{")
    edit("adpcm_decode_block(ram_block(v->cur, tmp), v->buf, &v->hist)" "voice_decode(v, ram_block(v->cur, tmp))")
    edit("adpcm_decode_block(ram_block(a, tmp), v->buf, &v->hist)" "voice_decode(v, ram_block(a, tmp))")
    # the reverb's filters, in NEON: 20 of their 39 taps are not 0 (and the centre, done apart), every other one. The
    # histories are kept twice over, so that the last 39 samples are always in one piece.
    edit("    int16_t rv_in[2][RV_HIST];  " "    int16_t rv_in[2][RV_HIST * 2];  ")
    edit("    int16_t rv_out[2][RV_HIST]; " "    int16_t rv_out[2][RV_HIST * 2]; ")
    foreach(sample "rv_in[0]" "rv_in[1]" "rv_out[0]" "rv_out[1]")
        string(REPLACE "c->${sample}[pos] = " "c->${sample}[pos + RV_HIST] = c->${sample}[pos] = " text "${text}")
    endforeach()
    edit("    int32_t acc = 0;
    int k;

    for (k = 0; k < 19; k += 2)
        acc += spu2_reverb_fir[k] * ((int32_t)h[(p - (unsigned)k) & (RV_HIST - 1)] +
                                     h[(p - 38u + (unsigned)k) & (RV_HIST - 1)]);
    return acc;"
         "    /* spu2_reverb_fir's even taps */
    static const int16_t taps[20] = {-1,    2,     -10,  35,   -103, 266,  -616, 1332, -2960, 10246,
                                     10246, -2960, 1332, -616, 266,  -103, 35,   -10,  2,     -1};
    const int16_t *last = h + ((p - 38u) & (RV_HIST - 1)); /* 39 samples, the newest at the end */
    int16x8x2_t a = vld2q_s16(last), b = vld2q_s16(last + 16);
    int16x4x2_t c = vld2_s16(last + 32);
    int16x8_t ta, tb;
    int32x4_t sum;
    int32x2_t half;

    ta = vld1q_s16(taps);
    tb = vld1q_s16(taps + 8);
    sum = vmull_s16(vget_low_s16(a.val[0]), vget_low_s16(ta));
    sum = vmlal_s16(sum, vget_high_s16(a.val[0]), vget_high_s16(ta));
    sum = vmlal_s16(sum, vget_low_s16(b.val[0]), vget_low_s16(tb));
    sum = vmlal_s16(sum, vget_high_s16(b.val[0]), vget_high_s16(tb));
    sum = vmlal_s16(sum, c.val[0], vld1_s16(taps + 16));
    half = vadd_s32(vget_low_s32(sum), vget_high_s32(sum));
    return vget_lane_s32(vpadd_s32(half, half), 0);")
    edit("#include <stddef.h>" "#include <arm_neon.h>
#include <stddef.h>")
    # (a test: KF4_AUDIO_REVERB_SKIP=1 leaves the reverb out, its output silence, to time what it costs)
    edit("static void reverb_frame(core *c, const rv_plan *p, const int32_t wet[2], int32_t out[2])
{"
         "extern char *getenv(const char *);
static int reverb_skip = -1;

static void reverb_frame(core *c, const rv_plan *p, const int32_t wet[2], int32_t out[2])
{
    if (reverb_skip != 0) {
        if (reverb_skip < 0) {
            reverb_skip = getenv(\"KF4_AUDIO_REVERB_SKIP\") != NULL;
        }
        if (reverb_skip) {
            out[0] = out[1] = 0;
            return;
        }
    }")
    # The port's NGS reverb (port/audio/vita_ngs.c): a core whose tap is set gives its reverb's input there, a ring of
    # SPU2_REVERB_TAP_FRAMES frames by the SPU2's frame count, and makes no reverb of its own
    edit("    c->rv_in[0][pos + RV_HIST] = c->rv_in[0][pos] = (int16_t)wet[0];
"
         "    if (spu2_reverb_tap[c - S.c] != NULL) {
        int16_t *tap = spu2_reverb_tap[c - S.c] + (S.now & (SPU2_REVERB_TAP_FRAMES - 1)) * 2;

        tap[0] = (int16_t)wet[0];
        tap[1] = (int16_t)wet[1];
        if (spu2_reverb_tap_out[c - S.c] == NULL) {
            out[0] = out[1] = 0;
            return;
        }
    }
    c->rv_in[0][pos + RV_HIST] = c->rv_in[0][pos] = (int16_t)wet[0];
")
    # (and a test's: with an output tap too, the reverb is made as well and its output, before EVOL, goes there)
    edit("        for (ch = 0; ch < 2; ch++)
            out[ch] = c->rv_out[ch][(pos - 19u) & (RV_HIST - 1)];
    }
}"
         "        for (ch = 0; ch < 2; ch++)
            out[ch] = c->rv_out[ch][(pos - 19u) & (RV_HIST - 1)];
    }
    if (spu2_reverb_tap_out[c - S.c] != NULL) {
        int16_t *tap = spu2_reverb_tap_out[c - S.c] + (S.now & (SPU2_REVERB_TAP_FRAMES - 1)) * 2;

        tap[0] = (int16_t)out[0];
        tap[1] = (int16_t)out[1];
    }
}")
    edit("static int reverb_skip = -1;" "static int reverb_skip = -1;
#define SPU2_REVERB_TAP_FRAMES 2048
int16_t *volatile spu2_reverb_tap[2];
int16_t *volatile spu2_reverb_tap_out[2];")
    if(KF4_VITA_PROFILE) # (each stage tells the profiler the line it starts at: port/platform/vita.c)
        edit("/* --- State ---" "extern volatile uintptr_t port_profile_now;
#undef SPU2_LAP
#define SPU2_LAP(stage) ((void)(port_profile_now = 0xF0000000u + __LINE__))
/* --- State ---")
    endif()
    file(CONFIGURE OUTPUT ${edited} CONTENT "${text}" @ONLY) # (written only when it changes)
    get_target_property(sources ${target} SOURCES)
    list(REMOVE_ITEM sources spu2.c)
    target_compile_options(${target} PRIVATE -O3 -marm)
    set_target_properties(${target} PROPERTIES SOURCES "${sources};${edited}")
endfunction()
