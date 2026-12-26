// The PS Vita's renderer (vita_gs.h, docs/port/VITA.md): the GS's input drawn by the Vita's graphics chip through GXM.
//
// What reaches it is what reaches the PC renderer: the GIF's packets through the GIF front end (pcr_gif.h), with the
// game's models as native draws (port/include/port/render.h) instead of VU1's output. A native draw of VU1's program
// 0x000 (the maps, the sky, objects, items) is drawn here from its mesh, kept in the chip's memory, by a vertex shader
// that does the program's maths: the vertex matrix, the three lights and the ambient, the point lights, the fog. The
// chip cuts triangles at the edges of the view itself, so nothing here follows VU1's own clipping. The GIF's own
// primitives (the HUD, the menus, the clears) are drawn as the triangles and sprites they are. The textures are the
// texture store's (pcr_textures.h), palette textures kept as indices with their CLUT as the chip's palette.
//
// The skinned models (program 0x280: the creatures and people) are native draws too, of a shader of their own
// (draw_skinned).
//
// The effects (program 0x700) and the creatures' shadows (0x5A0) are draws of program 0x000's shader (draw_native).
//
// Nothing here is exact to the GS: no game logic reads what is drawn. Not drawn yet (counted, --stats): points and
// lines, mipmaps.
//
// One GXM scene is one of the game's frames: opened at the first draw into a frame's buffer, ended when a vblank
// shows that buffer. All of it runs on the DMA controller's thread.
#include "chip_store.h"
#include "vita_gs.h"

#include <arm_neon.h>
#include <psp2/common_dialog.h>
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/dmac.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <psp2/rtc.h>
#include <array>
#include <atomic>
#include <malloc.h>
#include <new>
#include <vitashark.h>

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <deque>
#include <vector>

#include "../../render/render_internal.hpp"
#include "../../render/vu1_record.hpp"
#include "../../render/pass_draw.hpp"
#include "../../render/ripple.hpp"
#include "../shared/block_owners.h"
#include "../shared/known_uploads.h"
#include "../shared/gsn_vram.h"
#include "../shared/pcr_gif.h"
#include "../shared/pcr_textures.h"
#include "../shared/straight_texels.h"

extern "C" {
#include "port/console.h"
#include "../../platform/vita_movie.h"
#include "port/extras.h"
#include "port/session.h"
#include "port/host.h"
#include "port/menu_model.h"
#include "port/signs.h"
#include "port/interp_camera.h"
#include "port/platform.h"
#include "port/settings.h"
#include "port/stage.h"
#include "port/quicksave.h"
#include "port/vita.h"
int SaveViews_Where(float *xzh); /* (game/save_views.c) */
extern double port_hitch_disc_ms; /* (port/platform/disc.c) */
}

extern "C" int _newlib_heap_size_user; // (port/platform/vita.c)

namespace {

// What the DMA thread is at, for the sampler (port/stage.h; KF4_VITA_STAGES): the part until this is let go
struct Stage {
    unsigned char was;
    explicit Stage(int now) : was(port_stage_dma) { port_stage_dma = static_cast<unsigned char>(now); }
    ~Stage() { port_stage_dma = was; }
    Stage(const Stage &) = delete;
    Stage &operator=(const Stage &) = delete;
};

using namespace pcr;

// Whether the water of a map with a reflection was out of sight in the frames last shown (Renderer::water_unseen),
// written at each vblank by the DMA thread and read by the game's (vita_gs_water_unseen)
std::atomic<bool> water_unseen_now{false};
std::atomic<bool> menu_models_drawn{false}; // (the program for them was made)
std::atomic<bool> dialog_wanted{false}; // (vita_gs_dialog)

constexpr uint32_t SCREEN_W = VITA_GS_WIDTH, SCREEN_H = VITA_GS_HEIGHT, SCREEN_STRIDE = 1024;
constexpr float GS_W = 640.0f, GS_H = 448.0f; // the game's frame
constexpr float VIEW_W = 726.0f;              // the frame's 4:3 on a screen 544 down
constexpr int SCREENS = 3;
// The sizes a frame can be drawn at (dynamic resolution: docs/port/VITA.md, "Dynamic resolution"): the whole screen, or
// one of the smaller pictures the Vita's display scales up to it itself, at no cost to the chip
struct ScreenSize {
    uint32_t w, h;
};
constexpr ScreenSize SIZES[] = {{960, 544}, {720, 408}, {640, 368}};
constexpr int NSIZES = 3;
// (the buffers drawn into: the screens, then those the game draws into to read as textures, the last a copy of a
// frame for a draw that reads the frame it is drawn into)
// (and room for a small buffer's second contents in a frame: Renderer::redrawn)
constexpr int VERSIONS_MOST = 4;
constexpr int SURFACES = SCREENS + 9 + VERSIONS_MOST, SNAPSHOT = SURFACES - 1;
constexpr uint32_t GS_BLOCKS = 16384; // the GS's memory, in 256-byte blocks
constexpr uint32_t FRAME_BLOCKS = 640 * 448 * 4 / 256; // a frame's 256-byte blocks of the GS's memory
constexpr uint32_t MESH_BYTES = 24u << 20, MESH_MORE_BYTES = 12u << 20, TEXTURE_BYTES = 32u << 20, PRIM_BYTES = 1u << 20, PICTURE_BYTES = 4u << 20;
// (the primitives' memories: three, and six with pictures between, whose tape reads a frame's until the picture is drawn;
// BETWEEN_NOTIFY: the place in the chip's notifications of a picture between's scene)
constexpr int PRIM_ARENAS = 6, BETWEEN_NOTIFY = PRIM_ARENAS;
constexpr size_t PRIM_MORE = 4; // (the blocks a primitives' memory may have more: take_prims)
constexpr uint32_t MESH_VERTEX = 28, PRIM_VERTEX = 32, SKIN_VERTEX = 64, MENU_VERTEX = sizeof(PortMenuVertex);

// (every draw call given to the chip, for the counts on the screen)
uint32_t draw_calls;

// ---- A picture between two of the game's frames (--frame-rate 60; docs/port/VITA.md, "Pictures between") -----------
// The game draws 30 frames a second in play. With the switch on, everything the renderer tells the chip while it draws
// a frame into a screen's buffer is also kept, as a list of words (the tape): the programs, the pixel state, the
// textures, the uniforms, the vertex memory and each draw call. When the frame is whole (the first vblank after its
// chain), the tape is played again into a buffer of its own, with the vertex matrix of every model the world's
// camera drew taken on to the camera half way from the frame before's (T_MOVE), and that buffer is put on the
// screen for the vblank between the two frames. Nothing the game sent is read again, so a picture between costs the
// chip's calls and no more. The frame itself is drawn as without the switch, but for the models in view of the frame
// before's camera and not of this one's, which are drawn too (out of the picture): the picture between needs them.
enum : uint32_t {
    T_VERTEX = 1,   // a vertex program: its address
    T_FRAGMENT,     // a fragment program: its address
    T_STREAM,       // the vertex memory
    T_STENCIL_REF,  // the stencil's reference
    T_RESERVE_V,    // a vertex uniform buffer taken; the T_UNIFORMs that follow are its
    T_RESERVE_F,    // a fragment one
    T_UNIFORM,      // | count << 8: a parameter's address, count floats
    T_TEXTURE,      // a SceGxmTexture
    T_STENCIL_FUNC, // | func << 8 | fail << 12 | zfail << 16 | zpass << 20
    T_DEPTH,        // | func << 8 | write << 31
    T_DRAW,         // the indices, their count
    T_SPLIT,        // the world's end (dynamic resolution): what follows is drawn at the whole size, over the world scaled up
    T_MOVE,         // | flags: the VertexProgram, the camera's index, gw, gh, ofx, ofy, zmax, the vertex matrix (two
                    // with T_MOVE_SKIN): the uniforms just set are for this frame's camera
};
constexpr uint32_t T_MOVE_SKIN = 1u << 8, T_MOVE_FAR = 1u << 9, T_MOVE_CUT = 1u << 10;
// (T_MOVE_HELD: the matrices are the picture's already, not moved by the camera: the arm's, half way from its place in
// the frame before, before the eye; arm_between)
constexpr uint32_t T_MOVE_HELD = 1u << 11;
constexpr uint32_t TEXTURE_WORDS = (sizeof(SceGxmTexture) + 3) / 4;

// A camera of the frame (RdDraw::camera's index), and how the vertex matrices made with it move
struct TapeCamera {
    bool known = false;
    bool moves = false; // paired with the frame before's, which was elsewhere: `before` is made
    bool cut = false;   // (the mirror's) `plane` is made
    int from = -1;      // the frame before's it is paired with
    RdCamera cam;
    float before[16];   // from this camera's screen space to the frame before's camera's: S D S^-1
    float at[16];       // and to the picture's
    float plane[4];     // the mirror's cut at the water, for the picture's camera
};

// 4 x 4 matrices of VU layout as doubles (m[col * 4 + row]): out = a b, and the inverse
void mul4(double *out, const double *a, const double *b) {
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            out[col * 4 + row] = a[row] * b[col * 4] + a[4 + row] * b[col * 4 + 1] + a[8 + row] * b[col * 4 + 2] +
                                 a[12 + row] * b[col * 4 + 3];
        }
    }
}

bool inverse4(double *inv, const double *m) {
    double a[4][8];
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            a[r][c] = m[c * 4 + r];
            a[r][4 + c] = r == c ? 1.0 : 0.0;
        }
    }
    for (int c = 0; c < 4; c++) {
        int best = c;
        for (int r = c + 1; r < 4; r++) {
            if (std::fabs(a[r][c]) > std::fabs(a[best][c])) {
                best = r;
            }
        }
        if (std::fabs(a[best][c]) < 1e-12) {
            return false;
        }
        for (int k = 0; k < 8; k++) {
            std::swap(a[c][k], a[best][k]);
        }
        const double d = 1.0 / a[c][c];
        for (int k = 0; k < 8; k++) {
            a[c][k] *= d;
        }
        for (int r = 0; r < 4; r++) {
            if (r != c && a[r][c] != 0.0) {
                const double f = a[r][c];
                for (int k = 0; k < 8; k++) {
                    a[r][k] -= f * a[c][k];
                }
            }
        }
    }
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            inv[c * 4 + r] = a[r][4 + c];
        }
    }
    return true;
}

// A vertex matrix (to the screen's space) taken on by a camera's move there: out = move vm
// (four numbers at once: each is multiplied and added in the order written, move[row] * v[0] + move[4 + row] * v[1] ...)
inline void moved(const float *move, const float *vm, float *out) {
    const float32x4_t m0 = vld1q_f32(move), m1 = vld1q_f32(move + 4), m2 = vld1q_f32(move + 8), m3 = vld1q_f32(move + 12);
    for (int col = 0; col < 4; col++) {
        const float32x4_t v = vld1q_f32(&vm[col * 4]);
        float32x4_t sum = vmulq_lane_f32(m0, vget_low_f32(v), 0);
        sum = vaddq_f32(sum, vmulq_lane_f32(m1, vget_low_f32(v), 1));
        sum = vaddq_f32(sum, vmulq_lane_f32(m2, vget_high_f32(v), 0));
        sum = vaddq_f32(sum, vmulq_lane_f32(m3, vget_high_f32(v), 1));
        vst1q_f32(&out[col * 4], sum);
    }
}

// A model's matrix (VU layout) split: its linear part a turn r (r[row][col], proper) by the rest s (r's transpose times
// it), as part_moves.cpp's split
bool split_turn(const float *m, double r[3][3], double s[3][3]) {
    double c[3][3];
    for (int j = 0; j < 3; j++) {
        for (int i = 0; i < 3; i++) {
            c[j][i] = m[j * 4 + i];
        }
    }
    const double n0 = sqrt(c[0][0] * c[0][0] + c[0][1] * c[0][1] + c[0][2] * c[0][2]);
    if (!(n0 > 1e-9) || !std::isfinite(n0)) {
        return false;
    }
    const double r0[3] = {c[0][0] / n0, c[0][1] / n0, c[0][2] / n0};
    const double d = r0[0] * c[1][0] + r0[1] * c[1][1] + r0[2] * c[1][2];
    const double u[3] = {c[1][0] - d * r0[0], c[1][1] - d * r0[1], c[1][2] - d * r0[2]};
    const double n1 = sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    if (!(n1 > 1e-9 * n0) || !std::isfinite(n1)) {
        return false;
    }
    const double r1[3] = {u[0] / n1, u[1] / n1, u[2] / n1};
    const double r2[3] = {r0[1] * r1[2] - r0[2] * r1[1], r0[2] * r1[0] - r0[0] * r1[2], r0[0] * r1[1] - r0[1] * r1[0]};
    const double *rc[3] = {r0, r1, r2};
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            r[i][j] = rc[j][i];
            s[i][j] = rc[i][0] * c[j][0] + rc[i][1] * c[j][1] + rc[i][2] * c[j][2];
        }
    }
    return true;
}

// A turn's quaternion (w, x, y, z), and back
void quaternion_of(const double r[3][3], double q[4]) {
    const double tr = r[0][0] + r[1][1] + r[2][2];
    if (tr > 0.0) {
        const double t = sqrt(tr + 1.0) * 2.0;
        q[0] = t / 4.0, q[1] = (r[2][1] - r[1][2]) / t, q[2] = (r[0][2] - r[2][0]) / t, q[3] = (r[1][0] - r[0][1]) / t;
    } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
        const double t = sqrt(1.0 + r[0][0] - r[1][1] - r[2][2]) * 2.0;
        q[0] = (r[2][1] - r[1][2]) / t, q[1] = t / 4.0, q[2] = (r[0][1] + r[1][0]) / t, q[3] = (r[0][2] + r[2][0]) / t;
    } else if (r[1][1] > r[2][2]) {
        const double t = sqrt(1.0 + r[1][1] - r[0][0] - r[2][2]) * 2.0;
        q[0] = (r[0][2] - r[2][0]) / t, q[1] = (r[0][1] + r[1][0]) / t, q[2] = t / 4.0, q[3] = (r[1][2] + r[2][1]) / t;
    } else {
        const double t = sqrt(1.0 + r[2][2] - r[0][0] - r[1][1]) * 2.0;
        q[0] = (r[1][0] - r[0][1]) / t, q[1] = (r[0][2] + r[2][0]) / t, q[2] = (r[1][2] + r[2][1]) / t, q[3] = t / 4.0;
    }
}

void turn_of(const double q[4], double r[3][3]) {
    const double w = q[0], x = q[1], y = q[2], z = q[3];
    r[0][0] = 1 - 2 * (y * y + z * z), r[0][1] = 2 * (x * y - w * z), r[0][2] = 2 * (x * z + w * y);
    r[1][0] = 2 * (x * y + w * z), r[1][1] = 1 - 2 * (x * x + z * z), r[1][2] = 2 * (y * z - w * x);
    r[2][0] = 2 * (x * z - w * y), r[2][1] = 2 * (y * z + w * x), r[2][2] = 1 - 2 * (x * x + y * y);
}

// A model's matrix t of the way from a to b: its turn the shorter way round, the rest of its linear part (its scale)
// and its place straight. False when they are too far apart to be a move (more than a half turn, or a jump).
bool model_between(const float *a, const float *b, double t, float *out) {
    double ra[3][3], sa[3][3], rb[3][3], sb[3][3], qa[4], qb[4], q[4], r[3][3];
    if (!split_turn(a, ra, sa) || !split_turn(b, rb, sb)) {
        return false;
    }
    const double dx = b[12] - a[12], dy = b[13] - a[13], dz = b[14] - a[14];
    if (!(dx * dx + dy * dy + dz * dz < 400.0 * 400.0)) {
        return false;
    }
    quaternion_of(ra, qa);
    quaternion_of(rb, qb);
    double dot = qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3];
    if (dot < 0.0) {
        dot = -dot;
        for (double &v : qb) {
            v = -v;
        }
    }
    if (dot < 0.0) {
        return false;
    }
    double wa = 1.0 - t, wb = t;
    if (dot < 0.9995) {
        const double angle = acos(dot), sine = sin(angle);
        if (angle > 1.6) {
            return false; // (more than 90 degrees in a frame's time: a jump)
        }
        wa = sin((1.0 - t) * angle) / sine;
        wb = sin(t * angle) / sine;
    }
    double n = 0.0;
    for (int i = 0; i < 4; i++) {
        q[i] = wa * qa[i] + wb * qb[i];
        n += q[i] * q[i];
    }
    n = sqrt(n);
    if (!(n > 1e-9)) {
        return false;
    }
    for (double &v : q) {
        v /= n;
    }
    turn_of(q, r);
    for (int j = 0; j < 3; j++) {
        for (int i = 0; i < 3; i++) {
            double sum = 0.0;
            for (int k = 0; k < 3; k++) {
                sum += r[i][k] * (sa[k][j] + (sb[k][j] - sa[k][j]) * t);
            }
            out[j * 4 + i] = float(sum);
        }
        out[j * 4 + 3] = a[j * 4 + 3] + (b[j * 4 + 3] - a[j * 4 + 3]) * float(t);
    }
    for (int i = 12; i < 16; i++) {
        out[i] = a[i] + (b[i] - a[i]) * float(t);
    }
    return true;
}

// A camera's world to view as interp_camera.h has it, and whether it is a turn and a move (not a mirror's)
InterpCamera interp_of(const RdCamera &c, bool &proper) {
    InterpCamera out;
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 3; col++) {
            out.r[row][col] = c.view[col][row];
        }
        out.t[row] = c.view[3][row];
    }
    for (int col = 0; col < 3; col++) {
        out.eye[col] = -(out.r[0][col] * out.t[0] + out.r[1][col] * out.t[1] + out.r[2][col] * out.t[2]);
    }
    const double (*r)[3] = out.r;
    const double det = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) - r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
                       r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
    proper = det > 0.9 && det < 1.1;
    return out;
}

// For camera c, the move in its screen's space that is the camera going to `to`: S (to's view) (c's view)^-1 S^-1.
// What c's world_screen is besides S and its view (the mirror) stays as it is: the move goes in front of it.
bool screen_move_exact(const RdCamera &c, const InterpCamera &to, double p[16]) {
    double v[16], v_inv[16], sc[16], sc_inv[16], vt[16] = {}, d[16], sd[16];
    for (int i = 0; i < 16; i++) {
        v[i] = (&c.view[0][0])[i];
        sc[i] = (&c.screen[0][0])[i];
    }
    if (!inverse4(v_inv, v) || !inverse4(sc_inv, sc)) {
        return false;
    }
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 3; col++) {
            vt[col * 4 + row] = to.r[row][col];
        }
        vt[12 + row] = to.t[row];
    }
    vt[15] = 1.0;
    mul4(d, vt, v_inv);
    mul4(sd, sc, d);
    mul4(p, sd, sc_inv);
    return true;
}

bool screen_move(const RdCamera &c, const InterpCamera &to, float out[16]) {
    double p[16];
    if (!screen_move_exact(c, to, p)) {
        return false;
    }
    for (int i = 0; i < 16; i++) {
        out[i] = float(p[i]);
    }
    return true;
}

// The counts on the screen's letters: 5 by 7, a row after a row
struct HudGlyph {
    char c;
    const char *rows;
};
const HudGlyph hud_font[] = {
    {'A', ".###.#...##...#######...##...##...#"},
    {'B', "####.#...##...#####.#...##...#####."},
    {'C', ".###.#...##....#....#....#...#.###."},
    {'D', "####.#...##...##...##...##...#####."},
    {'E', "######....#....####.#....#....#####"},
    {'F', "######....#....####.#....#....#...."},
    {'G', ".###.#...##....#.####...##...#.####"},
    {'H', "#...##...##...#######...##...##...#"},
    {'I', ".###...#....#....#....#....#...###."},
    {'J', "..###...#....#....#....#.#..#..##.."},
    {'K', "#...##..#.#.#..##...#.#..#..#.#...#"},
    {'L', "#....#....#....#....#....#....#####"},
    {'M', "#...###.###.#.##.#.##...##...##...#"},
    {'N', "#...###..##.#.##..###...##...##...#"},
    {'O', ".###.#...##...##...##...##...#.###."},
    {'P', "####.#...##...#####.#....#....#...."},
    {'Q', ".###.#...##...##...##.#.##..#..##.#"},
    {'R', "####.#...##...#####.#.#..#..#.#...#"},
    {'S', ".#####....#.....###.....#....#####."},
    {'T', "#####..#....#....#....#....#....#.."},
    {'U', "#...##...##...##...##...##...#.###."},
    {'V', "#...##...##...##...##...#.#.#...#.."},
    {'W', "#...##...##...##.#.##.#.###.###...#"},
    {'X', "#...##...#.#.#...#...#.#.#...##...#"},
    {'Y', "#...##...#.#.#...#....#....#....#.."},
    {'Z', "#####....#...#...#...#...#....#####"},
    {'0', ".###.#...##..###.#.###..##...#.###."},
    {'1', "..#...##....#....#....#....#...###."},
    {'2', ".###.#...#....#...#...#...#...#####"},
    {'3', "####.....#....#.###.....#....#####."},
    {'4', "...#...##..#.#.#..#.#####...#....#."},
    {'5', "######....####.....#....##...#.###."},
    {'6', ".###.#....#....####.#...##...#.###."},
    {'7', "#####....#...#...#...#....#....#..."},
    {'8', ".###.#...##...#.###.#...##...#.###."},
    {'9', ".###.#...##...#.####....#....#.###."},
    {'.', "..............................#...."},
    {'/', "....#....#...#...#...#...#....#...."},
    {'(', "...#...#...#....#....#.....#.....#."},
    {')', ".#.....#.....#....#....#...#...#..."},
    {'-', "...............###................."}};
constexpr uint32_t HUD_VERTICES = 8192, HUD_LINES = 4, HUD_BUFFERS = 3;

uint64_t now_us() {
    return sceKernelGetProcessTimeWide();
}

// A GXM call's answer: the first few errors of each call go to the log
int checked(int err, const char *what) {
    static int logged;
    if (err < 0 && logged < 40) {
        logged++;
        fprintf(stderr, "[vita gs] %s: 0x%08x\n", what, unsigned(err));
    }
    return err;
}

uint32_t bits(uint64_t v, uint32_t at, uint32_t n) {
    return uint32_t(v >> at) & ((1u << n) - 1u);
}

uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0xFF51AFD7ED558CCDull;
    return h ^ (h >> 32);
}

// An upload's bytes as one number: four 32-bit sums side by side, each a rotate and two multiplies a word (xxHash's
// round). A Vita's CPU multiplies 32 bits at a time and the sums do not wait for each other: mix() a 64-bit word at a
// time took most of 10 ms for the title screen's 1.5 MB, sent every vblank.
uint64_t hash_upload(const uint8_t *p, size_t n) {
    uint32_t a = 0x9E3779B1u, b = 0x85EBCA77u, c = 0xC2B2AE3Du, d = 0x27D4EB2Fu;
    auto round = [](uint32_t sum, uint32_t word) {
        sum += word * 0x85EBCA77u;
        return (sum << 13 | sum >> 19) * 0x9E3779B1u;
    };
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        uint32_t w[4];
        memcpy(w, p + i, 16);
        a = round(a, w[0]);
        b = round(b, w[1]);
        c = round(c, w[2]);
        d = round(d, w[3]);
    }
    uint64_t h = mix(mix(uint64_t(a) | uint64_t(b) << 32, uint64_t(c) | uint64_t(d) << 32), n);
    for (; i < n; i++) {
        h = mix(h, p[i]);
    }
    return h;
}

uint64_t hash_words(const uint32_t *p, size_t n) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    for (size_t i = 0; i + 1 < n; i += 2) {
        h = mix(h, uint64_t(p[i]) | uint64_t(p[i + 1]) << 32);
    }
    return h;
}

// ---- The chip's memory ------------------------------------------------------------------------------
struct Arena {
    uint8_t *base = nullptr;
    uint32_t size = 0, used = 0;
    void *take(uint32_t bytes, uint32_t align) {
        uint32_t at = (used + align - 1) & ~(align - 1);
        if (at + bytes > size) {
            return nullptr;
        }
        used = at + bytes;
        return base + at;
    }
};

void *gpu_block(SceKernelMemBlockType type, uint32_t size, uint32_t attributes) {
    uint32_t align = type == SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW            ? 256u * 1024u
                     : type == SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW ? 1024u * 1024u
                                                                                : 4096u;
    void *base = nullptr;
    size = (size + align - 1) & ~(align - 1);
    SceUID uid = sceKernelAllocMemBlock("kf4_gpu", type, size, nullptr);
    if (uid < 0 || sceKernelGetMemBlockBase(uid, &base) < 0) {
        fprintf(stderr, "[vita gs] no block of %u bytes (0x%08x)\n", size, unsigned(uid));
        return nullptr;
    }
    int err = sceGxmMapMemory(base, size, SceGxmMemoryAttribFlags(attributes));
    if (err < 0) {
        fprintf(stderr, "[vita gs] a block of %u bytes not mapped (0x%08x)\n", size, unsigned(err));
        return nullptr;
    }
    return base;
}

// main memory for the CPU alone, not the C heap's (nullptr: none)
void *memory_block(const char *name, SceKernelMemBlockType type, uint32_t size) {
    void *base = nullptr;
    SceUID uid = sceKernelAllocMemBlock(name, type, (size + 4095) & ~4095u, nullptr);
    if (uid < 0 || sceKernelGetMemBlockBase(uid, &base) < 0) {
        fprintf(stderr, "[vita gs] no block of %u bytes for %s (0x%08x)\n", size, name, unsigned(uid));
        return nullptr;
    }
    return base;
}

void *usse_block(uint32_t size, bool vertex, unsigned int *offset) {
    void *base = nullptr;
    size = (size + 4095u) & ~4095u;
    SceUID uid = sceKernelAllocMemBlock("kf4_usse", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, size, nullptr);
    if (uid < 0 || sceKernelGetMemBlockBase(uid, &base) < 0) {
        return nullptr;
    }
    int err = vertex ? sceGxmMapVertexUsseMemory(base, size, offset) : sceGxmMapFragmentUsseMemory(base, size, offset);
    return err < 0 ? nullptr : base;
}

void *patcher_alloc(void *, SceSize size) {
    return malloc(size);
}
void patcher_free(void *, void *p) {
    free(p);
}

// ---- The shaders (Cg, compiled on the Vita by its own compiler module through vitaShaRK, and kept as files) -----------
// A native draw of program 0x000: port/render/shaders/vu1_000_maths.h in plain floats. aPos is the vertex's position
// as VU1 memory has it; uM0-3 the rows of the vertex matrix taken on to the chip's clip space; the lights' dots, the
// colours and the point lights as lit_colour's. The fog is a corner's (vertex_fog_source). UCOL: program 0x700's (the
// effects: port/platform/vu1_hle_700.c), whose vertices have no colour of their own: the lights' times the model's colour
// (VU1 0x64), its alpha the model's.
//
// The fog, at the corners as the PS2 has it. VU1 makes a corner's value, A + B / w held to 0 to 1 (1 no fog), and the GS
// runs it evenly over the screen: a large triangle that reaches into the fog grows dark from its near corner on. Made at
// each pixel the fog starts at one depth, a straight line across a floor. What the chip carries over a triangle is even in
// the world, so a corner gives its fog times w, and w: the one over the other is even on the screen (the fragment program).
// A triangle with a corner behind the eye or out of the range the GS can draw (2048 pixels from the middle) the game cuts
// into 16 (ModelScreen_CutClippedTriangles), each with its corners' fog. The chip draws it whole: such a corner's number,
// A w + B / 2, brings the start of the fog to about where those pieces have it, and what it shares with the triangle beside
// it is that one's. It comes in from twice the range on, so that nothing jumps. fog_of's x, y and w are worked out again
// for it and not read from vPos: with vPos given to it the Vita's compiler placed the skinned models wrong (doors and
// knights gone, or small and far away). FOG_PIXEL (KF4_VITA_FOG=0): at each pixel
const char *const vertex_fog_source = R"(
#if FOG_PIXEL
float2 fog_of(float x, float y, float w) {
    return float2(w, 1.0);
}
#else
uniform float4 uFogAB;
float2 fog_of(float x, float y, float w) {
    float own = min(max(uFogAB.x * w + uFogAB.y, 0.0), w);
    float reach = max(max(abs(x) * 0.15625, abs(y) * 0.109375), 1.0);
    float outside = saturate(2.0 - w / reach);
    own = own + outside * max(uFogAB.x * w + uFogAB.y * 0.5 - own, 0.0);
    return float2(own, w);
}
#endif
)";

const char *const mesh_vertex_source = R"(
uniform float4 uM0;
uniform float4 uM1;
uniform float4 uM2;
uniform float4 uM3;
uniform float4 uL0;
uniform float4 uL1;
uniform float4 uL2;
uniform float4 uC0;
uniform float4 uC1;
uniform float4 uC2;
uniform float4 uAmb;
uniform float4 uTex;
#if PL
uniform float4 uPP[4];
uniform float4 uPC[4];
#endif
#if WAVE
uniform float4 uWave[16];
#endif
#if UCOL
uniform float4 uCol;
#endif
void main(float4 aPos, float4 aNrm, float2 aSt, float4 aCol,
          out float4 vPos : POSITION, out float4 vCol : COLOR0, out float4 vTex : TEXCOORD0) {
    vPos = float4(dot(uM0, aPos), dot(uM1, aPos), dot(uM2, aPos), dot(uM3, aPos));
    float3 n = aNrm.xyz * 0.000244140625;
    float3 d = max(float3(dot(uL0.xyz, n), dot(uL1.xyz, n), dot(uL2.xyz, n)), 0.0);
    float3 lit = uC0.xyz * d.x + uC1.xyz * d.y + uC2.xyz * d.z + uAmb.xyz;
#if UCOL
    float3 c = min(lit * uCol.xyz, 255.0);
    float a = min(uCol.w, 255.0);
#else
    float3 c = min(lit * aCol.xyz, 255.0);
    float a = aCol.w;
#endif
#if PL
    for (int i = 0; i < 4; i++) {
        float3 dd = uPP[i].xyz - aPos.xyz;
        float att = 1.0 - dot(dd, dd) * uPP[i].w;
        c = min(c + max(uPC[i].xyz * att, 0.0), 255.0);
    }
#endif
    vCol = float4(c, a) * 0.00392156862745;
    float2 st = aSt;
#if WAVE
    st = st + uWave[(int)aNrm.w].xy;
    st = st - 65536.0 * floor((st + 32768.0) * 0.0000152587890625);
#endif
    vTex = float4(st * uTex.xy, fog_of(dot(uM0, aPos), dot(uM1, aPos), dot(uM3, aPos)));
}
)";

// A native draw of program 0x280, the skinned models (port/render/shaders/vu1_280_maths.h in plain floats): a vertex
// is placed and lit by one of two matrix sets, the part's (0) or its parent's (1). Its colour is
// the lights' times the draw's tint. VU1's is u = (the batch's first colour) * scale + bias, carried on from vertex
// to vertex; the game's models all have a scale of 0 (Model_Init's, never written again), so here it is the bias
// alone, and a draw with another scale is counted (--stats). The alpha is the vertex's by uScale.w, plus uBias.w.
// The point lights are in the space of a set of their own, with the first set's falloff. aCol.w is twice the
// vertex's set plus the point lights' set. SPHERE: the
// second pass (the shine), its texture place from the normal turned by the set's sphere matrix, white with the
// alpha of the batch's second vertex (aSt.w).
const char *const skin_vertex_source = R"(
uniform float4 uM[8];
uniform float4 uL[6];
uniform float4 uC0;
uniform float4 uC1;
uniform float4 uC2;
uniform float4 uAmb;
uniform float4 uTex;
uniform float4 uScale;
uniform float4 uBias;
uniform float4 uSph[4];
#if PL
uniform float4 uPP[8];
uniform float4 uPC[4];
#endif
void main(float4 aPos, float4 aNrm, float4 aSt, float4 aCol,
          out float4 vPos : POSITION, out float4 vCol : COLOR0, out float4 vTex : TEXCOORD0) {
    float4 p = aPos;
    float sets = floor(aCol.w * 0.5 + 0.25);
    int s = (int)sets;
    float w = dot(uM[s * 4 + 3], p);
    vPos = float4(dot(uM[s * 4], p), dot(uM[s * 4 + 1], p), dot(uM[s * 4 + 2], p), w);
#if SPHERE
    vCol = float4(1.0, 1.0, 1.0, min(aSt.w * uScale.w + uBias.w, 255.0) * 0.00392156862745);
    float2 st = float2(dot(uSph[s * 2].xyz, aNrm.xyz), dot(uSph[s * 2 + 1].xyz, aNrm.xyz)) * 0.5 + 0.5;
    vTex = float4(st * uTex.xy, fog_of(dot(uM[s * 4], p), dot(uM[s * 4 + 1], p), w));
#else
    float3 d = max(float3(dot(uL[s * 3].xyz, aNrm.xyz), dot(uL[s * 3 + 1].xyz, aNrm.xyz), dot(uL[s * 3 + 2].xyz, aNrm.xyz)), 0.0);
    float3 lit = uC0.xyz * d.x + uC1.xyz * d.y + uC2.xyz * d.z + uAmb.xyz;
    float3 c = min(lit * uBias.xyz, 255.0);
#if PL
    int ps = (int)(aCol.w - sets * 2.0 + 0.25) * 4;
    for (int i = 0; i < 4; i++) {
        float3 dd = uPP[ps + i].xyz - aPos.xyz;
        float att = 1.0 - dot(dd, dd) * uPP[i].w;
        c = min(c + max(uPC[i].xyz * att, 0.0), 255.0);
    }
#endif
    vCol = float4(c, min(aSt.z * uScale.w + uBias.w, 255.0)) * 0.00392156862745;
    vTex = float4(aSt.xy * uTex.xy, fog_of(dot(uM[s * 4], p), dot(uM[s * 4 + 1], p), w));
#endif
}
)";

// A part of a menu's model (port/include/port/menu_model.h): uM the rows of its matrix and its parent's to clip space,
// uSph the first two rows of each to the world, which the shine's texture is read by (vu0_transform_normal). uScale: how
// much of the points' own colour and of uCol; whether it is the shine. One program for both, so that the shine's depth
// is its surface's
const char *const menu_vertex_source = R"(
uniform float4 uM[8];
uniform float4 uSph[4];
uniform float4 uCol;
uniform float4 uScale;
uniform float4 uTex;
void main(float4 aPos, float4 aNrm, float2 aSt, float4 aCol,
          out float4 vPos : POSITION, out float4 vCol : COLOR0, out float4 vTex : TEXCOORD0) {
    float4 p = float4(aPos.xyz, 1.0);
    int r = (int)(aPos.w + 0.25);
    int n = (int)(aNrm.w + 0.25);
    float w = dot(uM[r + 3], p);
    vPos = float4(dot(uM[r], p), dot(uM[r + 1], p), dot(uM[r + 2], p), w);
    vCol = aCol * uScale.x + uCol;
    float2 shine = float2(dot(uSph[n].xyz, aNrm.xyz), dot(uSph[n + 1].xyz, aNrm.xyz)) * 0.5 + 0.5;
    vTex = float4((aSt * (1.0 - uScale.y) + shine * uScale.y) * uTex.xy, w, 1.0);
}
)";

// The GIF's own primitives: placed on the CPU, the fog VU1's (even on the screen: as vertex_fog_source has it)
const char *const prim_vertex_source = R"(
void main(float4 aPos, float3 aTex, float4 aCol,
          out float4 vPos : POSITION, out float4 vCol : COLOR0, out float4 vTex : TEXCOORD0) {
    vPos = aPos;
    vCol = aCol;
#if FOG_PIXEL
    vTex = float4(aTex, 1.0);
#else
    vTex = float4(aTex.xy, aTex.z * aPos.w, aPos.w);
#endif
}
)";

// The small effects drawn together (Renderer::effect_waits): placed in the world and lit by the CPU, S and T as the mesh
// has them
const char *const effect_vertex_source = R"(
uniform float4 uM0;
uniform float4 uM1;
uniform float4 uM2;
uniform float4 uM3;
uniform float4 uTex;
void main(float4 aPos, float2 aSt, float4 aCol,
          out float4 vPos : POSITION, out float4 vCol : COLOR0, out float4 vTex : TEXCOORD0) {
    vPos = float4(dot(uM0, aPos), dot(uM1, aPos), dot(uM2, aPos), dot(uM3, aPos));
    vCol = aCol;
    vTex = float4(aSt * uTex.xy, fog_of(dot(uM0, aPos), dot(uM1, aPos), dot(uM3, aPos)));
}
)";

// The GS's pixel: the texture function (TFX, TCC), the alpha test, the fog; alpha leaves as the blend's factor
// (the GS's 0x80 is 1). Colours are 0 to 1 for the GS's 0 to 255.
const char *const fragment_source = R"(
#if TME
uniform sampler2D uTexture;
#endif
uniform half4 uFogCol;
uniform half4 uAlpha;
#if FOG_PIXEL
uniform float4 uFogAB;
#endif
half4 main(half4 vCol : COLOR0, float4 vTex : TEXCOORD0) : COLOR {
    half4 c = vCol;
#if TME
    half4 t = tex2D(uTexture, vTex.xy);
#if SURF
    t.w = t.w * 0.50196078;
#endif
#if TFX == 0
    c.xyz = t.xyz * vCol.xyz * 1.9921875;
#if TCC
    c.w = t.w * vCol.w * 1.9921875;
#endif
#elif TFX == 1
    c.xyz = t.xyz;
#if TCC
    c.w = t.w;
#endif
#elif TFX == 2
    c.xyz = t.xyz * vCol.xyz * 1.9921875 + vCol.w;
#if TCC
    c.w = t.w + vCol.w;
#endif
#else
    c.xyz = t.xyz * vCol.xyz * 1.9921875 + vCol.w;
#if TCC
    c.w = t.w;
#endif
#endif
#endif
#if AT
    if ((c.w - uAlpha.x) * uAlpha.y < 0.0) {
        discard;
    }
#endif
#if FOG && !FOG_PIXEL
    c.xyz = lerp(uFogCol.xyz, c.xyz, (half)saturate(vTex.z / vTex.w));
#elif FOG == 1
    c.xyz = lerp(uFogCol.xyz, c.xyz, (half)saturate(vTex.z));
#elif FOG == 2
    c.xyz = lerp(uFogCol.xyz, c.xyz, (half)saturate(uFogAB.x + uFogAB.y / vTex.z));
#endif
#if AFIX
    c.w = uAlpha.z;
#else
    c.w = c.w * 1.9921875;
#endif
    return saturate(c);
}
)";

void shark_log(const char *msg, shark_log_level level, int line) {
    fprintf(stderr, "[vita gs] shader %s, line %d: %s\n", level == SHARK_LOG_ERROR ? "error" : "note", line, msg);
}

bool shark_up = false, shark_failed = false;

// (KF4_VITA_FOG=0, a test: the fog made at each pixel, as before 2026-12-24: vertex_fog_source)
const char *fog_define() {
    static const bool pixel = getenv("KF4_VITA_FOG") && atoi(getenv("KF4_VITA_FOG")) == 0;
    return pixel ? "#define FOG_PIXEL 1\n" : "#define FOG_PIXEL 0\n";
}

// A shader's program: from its file if this source was compiled before, else compiled now and kept
const SceGxmProgram *compile(const std::string &source, shark_type type) {
    char path[128];
    uint64_t h = 0x9E3779B97F4A7C15ull;
    for (char c : source) {
        h = (h ^ uint8_t(c)) * 0x100000001B3ull;
    }
    snprintf(path, sizeof(path), "ux0:data/holyland/shaders/%016llx.gxp", (unsigned long long)h);
    if (FILE *f = fopen(path, "rb")) {
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        void *kept = size > 0 ? malloc(size_t(size)) : nullptr;
        bool read = kept && fread(kept, 1, size_t(size), f) == size_t(size);
        fclose(f);
        if (read && sceGxmProgramCheck(static_cast<const SceGxmProgram *>(kept)) >= 0) {
            return static_cast<const SceGxmProgram *>(kept);
        }
        free(kept);
    }
    if (!shark_up && !shark_failed) {
        int err = shark_init("ur0:data/libshacccg.suprx");
        if (err < 0) {
            err = shark_init_simple("ur0:data/libshacccg.suprx");
        }
        if (err < 0) {
            fprintf(stderr, "[vita gs] the shader compiler did not start (0x%08x): ur0:data/libshacccg.suprx is needed\n",
                    unsigned(err));
            shark_failed = true;
        } else {
            shark_install_log_cb(shark_log);
            shark_up = true;
        }
    }
    if (!shark_up) {
        return nullptr;
    }
    uint32_t size = uint32_t(source.size());
    uint64_t t0 = now_us();
    SceGxmProgram *made = shark_compile_shader(source.c_str(), &size, type);
    if (!made) {
        fprintf(stderr, "[vita gs] a shader did not compile\n");
        shark_clear_output();
        return nullptr;
    }
    void *kept = malloc(size);
    memcpy(kept, made, size);
    shark_clear_output();
    sceIoMkdir("ux0:data/holyland/shaders", 0777);
    if (FILE *f = fopen(path, "wb")) {
        fwrite(kept, 1, size, f);
        fclose(f);
    }
    fprintf(stderr, "[vita gs] a shader compiled in %.1f ms (%u bytes)\n", double(now_us() - t0) / 1000.0, size);
    return static_cast<const SceGxmProgram *>(kept);
}

// A program's uniform: where it is in the memory its uniforms are given in (at, in floats), when writing its floats
// there as they are is what sceGxmSetUniformDataF does, which is tried once when the program is made; -1: through that
// call, which took a third of a microsecond each, a dozen for a draw.
struct Uniform {
    const SceGxmProgramParameter *p = nullptr;
    int32_t at = -1;
    uint32_t size = 0; // in floats

    void find(const SceGxmProgram *gxp, const char *name) {
        p = sceGxmProgramFindParameterByName(gxp, name);
        at = -1;
        if (!p) {
            return;
        }
        size = sceGxmProgramParameterGetArraySize(p) * sceGxmProgramParameterGetComponentCount(p);
        const uint32_t place = sceGxmProgramParameterGetResourceIndex(p);
        const uint32_t words = std::max(1u, uint32_t(sceGxmProgramGetDefaultUniformBufferSize(gxp) / 4));
        if (size == 0 || size % 4 != 0 || place + size > words) {
            return;
        }
        std::vector<float> data(size), by_call(words), by_hand(words);
        for (uint32_t i = 0; i < size; i++) {
            data[i] = 1.0f + 0.37f * float(i);
        }
        if (sceGxmSetUniformDataF(by_call.data(), p, 0, size, data.data()) < 0) {
            return;
        }
        memcpy(&by_hand[place], data.data(), size_t(size) * 4);
        if (memcmp(by_call.data(), by_hand.data(), size_t(words) * 4) == 0) {
            at = int32_t(place);
        }
    }
    void set(void *buffer, uint32_t count, const float *data) const {
        if (at < 0 || count > size) {
            sceGxmSetUniformDataF(buffer, p, 0, count, data);
            return;
        }
        float *to = static_cast<float *>(buffer) + at;
        for (uint32_t i = 0; i < count; i += 4) { // (count: whole rows of four)
            vst1q_f32(to + i, vld1q_f32(data + i));
        }
    }
    explicit operator bool() const { return p != nullptr; }
};

struct VertexProgram {
    const SceGxmProgram *gxp = nullptr;
    SceGxmVertexProgram *program = nullptr;
    Uniform m[4], l[3], c[3], amb, tex, pp, pc, wave, col, cut, fogab;
    // (the skinned models': the two sets' matrix rows and light rows, the tint, the sphere matrices' rows)
    Uniform sets, set_lights, scale, bias, sphere;
};

struct FragmentShader {
    SceGxmShaderPatcherId id = nullptr;
    const SceGxmProgram *gxp = nullptr;
    Uniform fogcol, alpha, fogab;
    bool uniforms = false, failed = false;
};

struct FragmentProgram {
    SceGxmFragmentProgram *program = nullptr;
    FragmentShader *shader = nullptr;
};

// Fragment shader variants (the bits of a variant's number)
// (F_SURF: the texture is a buffer drawn into here, whose alpha is kept as twice the GS's)
enum : uint32_t { F_TME = 1, F_TFX = 2 /* two bits */, F_TCC = 8, F_AT = 16, F_FOG = 32 /* two bits */, F_AFIX = 128, F_SURF = 256 };

// ---- What a draw needs of the GS's registers ----------------------------------------------------------
struct Texels;
struct KeptPalette {
    void *at = nullptr;
    mutable uint32_t drawn = 0; // (the scene it was last drawn with, as far as the last look: Renderer::textures_let_go)
};
struct Bound {
    uint64_t epoch = 0;
    bool ok = false;
    mutable uint32_t used = 0;            // the scene it was last asked for in
    const Texels *from = nullptr;         // the memory it names, which is let go with every Bound of it
    const KeptPalette *palette = nullptr;
    SceGxmTexture texture;
    float sx = 1.0f, sy = 1.0f; // (a texture coordinate of the GS's, 0 to 1 over TW and TH, to the kept texture's)
    float w = 1.0f, h = 1.0f;   // the kept texture's size
    float ux = 1.0f, uy = 1.0f; // (a texel of the GS's to the kept texture's coordinates)
    float ox = 0.0f, oy = 0.0f; // where the GS's texel 0, 0 is in them (a buffer the game drew into: Screen)
    bool nearest = false;       // (a buffer the game drew into, read with no filter: add_primitive's `tex`)
    bool soft = false;          // (one of the uploads') some texel's alpha is under 0x80, the GS's 1
    uint64_t content = 0;       // (by_content_'s key it was last found or made by, 0: none)
    BlockOwners::Rect *rect = nullptr; // (the blocks it is read from, of this generation of owners_'s rectangles)
    uint32_t rect_generation = 0;
};

// A texture's texels in the chip's memory
struct Texels {
    const uint8_t *data = nullptr; // (null: not of the textures' store, a mod's file)
    uint32_t bytes = 0;
    mutable uint32_t drawn = 0; // (as KeptPalette's)
    SceGxmTexture texture{};
    uint32_t w = 0, h = 0;
    bool indexed = false;
    bool soft = false;  // (not indexed) some texel's alpha is under 0x80
    // (indexed) the palette's entries known to be used by a texel, and those known to be used by none
    PaletteEntries used, unused;
    bool finer = false; // (a mod's picture finer than the game's: w x h is the game's, its texels scale times that)
};

// The last finds in one of the unordered_maps below, by a few of the key's bits. A find there divides by the count
// of buckets, which a Vita's CPU has no instruction for (a library call), then follows the bucket's chain: with
// some thousands of finds a frame (a run's texture, its pixel program, a mesh) that was a few ms of each. The
// map's elements stay where they are until erased: forget() whenever one is.
template <class Value, size_t N> struct Recent {
    struct Entry {
        uint64_t key = 0;
        Value *value = nullptr;
    };
    Entry entries[N];
    static size_t place(uint64_t key) { return size_t(key ^ (key >> 17) ^ (key >> 43)) & (N - 1); }
    Value *find(uint64_t key) const {
        const Entry &e = entries[place(key)];
        return e.value && e.key == key ? e.value : nullptr;
    }
    void put(uint64_t key, Value *value) { entries[place(key)] = Entry{key, value}; }
    void forget() {
        for (Entry &e : entries) {
            e = Entry();
        }
    }
};

// A copy into the chip's memory, which is not cached: 64 bytes at a time, as a few large writes cost it what as many
// small ones do (the C library's copy writes words)
static void copy_to_chip(uint8_t *to, const uint8_t *from, size_t n) {
    for (; n >= 64; n -= 64, to += 64, from += 64) {
        __builtin_prefetch(from + 256);
        uint8x16x4_t v;
        v.val[0] = vld1q_u8(from);
        v.val[1] = vld1q_u8(from + 16);
        v.val[2] = vld1q_u8(from + 32);
        v.val[3] = vld1q_u8(from + 48);
        asm volatile("vstmia %0, {%q1, %q2, %q3, %q4}" : : "r"(to), "w"(v.val[0]), "w"(v.val[1]), "w"(v.val[2]), "w"(v.val[3]) : "memory");
    }
    if (n) {
        memcpy(to, from, n);
    }
}

struct Setup {
    bool draw = false;
    int screen = -1;
    uint32_t variant = 0, blend = 0;
    SceGxmDepthFunc zfunc = SCE_GXM_DEPTH_FUNC_ALWAYS;
    bool zwrite = false;
    float alpha[4] = {0, 1, 1, 0}, fogcol[4] = {0, 0, 0, 0};
    const Bound *texture = nullptr;
    float zmax = 65535.0f, ofx = 0, ofy = 0;
    // The test of the frame's alpha (TEST's DATE), by the stencil: 0 none; 1 drawn where the stencil is 0, which
    // the draw makes 1 (DATM 0 with FBA: each pixel once); 2 where it is 0; 3 where it is 1; 4 drawn everywhere,
    // making it 1 (FBA without DATE: the MP bar's mask, Hud_Draw, which its fill is then drawn through)
    uint8_t stencil = 0;
    float gw = GS_W, gh = GS_H; // the size, in the GS's pixels, of the buffer drawn into
};

struct Screen {
    uint8_t *pixels = nullptr;
    SceGxmColorSurface surface;
    SceGxmSyncObject *sync = nullptr;
    uint32_t fbp = 0xFFFFFFFFu;
    bool drawn = false; // a scene ended on it since it was last put on the screen
    int size = 0;       // (a buffer of a screen's size) the size (SIZES) its surface is set to and its picture drawn at
    int world = 0;      // (a screen, a picture between) the size its world was drawn at
    uint64_t used = 0;
    // The rest is for a buffer read as a texture as well: a screen, or one of the others the game draws into
    // (Renderer::surface_of: a scrolling texture's, the water's reflection, a frame's copy)
    SceGxmRenderTarget *target = nullptr;       // its own, when it is not a screen's size
    SceGxmDepthStencilSurface *depth = nullptr; // its own; null: the frames'
    SceGxmTexture texture;                      // its pixels as a texture
    uint32_t w = SCREEN_W, h = SCREEN_H, stride = SCREEN_STRIDE; // in the chip's pixels
    uint32_t fbw = 10;
    float gw = 640.0f, gh = 448.0f;                     // in the GS's
    float vx = (float(SCREEN_W) - 726.0f) / 2.0f, vw = 726.0f; // where the GS's pixels are across it
    uint32_t blocks = 640 * 448 * 4 / 256;      // of the GS's memory
    bool live = false;       // its pixels are what the GS's memory holds there: no upload over them since a draw
    bool depth_kept = false; // a scene drew into it since the last vblank: its depth is that scene's
    uint64_t scenes = 0, reads = 0;
    // (a small buffer: Renderer::redrawn) which of a frame's contents of that memory it has, whether it is the one drawn
    // into now, the game's frame it was last drawn in, whether a draw of that frame has read it since, and whether what it
    // holds is not the frame before's
    int version = 0;
    bool current = true, frame_read = false, stale = false;
    uint32_t frame = 0;
    // (with pictures between) which of the buffers that go on the screen its pixels are (on_screen's index), and the
    // last scene drawn into it: the chip writes done_serial, or a later scene's, at notify_[done_slot] when it is drawn
    int phys = -1;
    uint32_t done_slot = 0, done_serial = 0;
    bool done_any = false;
};

// A batch of primitives kept for a buffer whose scene is not open (Renderer::add_primitive)
struct Held {
    int slot;
    Setup setup;
    Bound bound; // (the setup's texture, which may be let go before the batch is drawn)
    bool textured;
    uint32_t at, count; // its vertices, in the memory for kept batches
};

// With pictures between, the buffers that go on the screen are the game's three (SCREENS), a spare for them and two
// for the pictures, and the renderer keeps their turns itself, without the chip's sync objects: those make a scene wait
// from its beginning for a buffer that is still on the screen, and with two pictures shown for each of the game's
// frames the buffer the game draws its next frame into is on the screen for most of that frame's drawing. Instead:
//  - on_screen[buffer] counts the times the buffer is on the screen or queued for it. The display's callback takes
//    one off for the buffer before, once the one after it is on the screen.
//  - a game's frame begun in a buffer that is on the screen with another queued after it goes into the
//    spare instead (begin_scene), and the buffer is the spare from then. What the buffer held is not copied (4 ms of
//    the chip's time for the screen's 522 thousand pixels): such a frame has the world's camera moving, and the
//    game draws all of it, as it must with its own two buffers, where what was there is two frames old;
//  - a scene's end waits a little for its buffer to be off the screen (end_scene), which after that is rare;
//    (Both also while no pictures between are made. They were not at first, and with the frames held for their turn,
//    FlipPace, half of the screen's vblanks then showed a frame being drawn over, the chip's tiles as a flight of stairs.)
//  - the callback waits for the chip to have drawn the buffer's last scene before it shows it.
constexpr int PHYS_SPARE = SCREENS, PHYS_BETWEEN = SCREENS + 1, PHYS_COUNT = SCREENS + 3;
std::atomic<int> on_screen[PHYS_COUNT];
std::atomic<int> display_queued; // the buffers queued for the screen and not on it yet

// KF4_VITA_FLOW=FROM,TO: between these vblanks of the game's, when each buffer is drawn, queued, put on the screen
// and waited for, in the log at the run's end (buffers: 0 and up the game's, then the spare, then the pictures between)
struct FlowLog {
    struct Event {
        uint32_t us, vblank;
        const char *what;
        int a, b;
    };
    static constexpr uint32_t MOST = 6000;
    Event *events = nullptr;
    std::atomic<uint32_t> used{0};
    std::atomic<uint32_t> vblank{0};
    uint32_t from = 0, to = 0;

    void start() {
        const char *range = getenv("KF4_VITA_FLOW");
        if (range && sscanf(range, "%u,%u", &from, &to) == 2) {
            events = new Event[MOST];
            atexit([] { extern void flow_print(); flow_print(); });
        }
    }
    void note(const char *what, int a = 0, int b = 0) {
        const uint32_t v = vblank.load(std::memory_order_relaxed);
        if (events && v >= from && v <= to) {
            const uint32_t i = used.fetch_add(1);
            if (i < MOST) {
                events[i] = {uint32_t(now_us()), v, what, a, b};
            }
        }
    }
} flow;
void flow_print() {
    const uint32_t n = std::min(flow.used.load(), FlowLog::MOST);
    for (uint32_t i = 0; i < n; i++) {
        const FlowLog::Event &e = flow.events[i];
        fprintf(stderr, "[flow] %8.2f ms (+%5.2f) vblank %u: %s %d %d\n", double(e.us - flow.events[0].us) / 1000.0,
                i ? double(e.us - flow.events[i - 1].us) / 1000.0 : 0.0, e.vblank, e.what, e.a, e.b);
    }
}

// With KF4_VITA_FLOW: when the chip is done with each scene, by the numbers it writes: of the frames' scenes (by the memory
// their vertices are in), of the pictures between, and FLOW_NOTIFY on, of what else is asked about
constexpr int FLOW_NOTIFY = 16, FLOW_SCENES = 24; // (the vertices of a frame's scene and of a picture between; its world)
int flow_thread(SceSize, void *arg) {
    volatile unsigned int *const notify = *static_cast<volatile unsigned int **>(arg);
    unsigned int was[FLOW_SCENES] = {};
    static const char *const what[4] = {"        chip: a scene drawn, its memory, number", "        chip: picture between drawn",
                                        "        chip: vertices done", "        chip: a world between drawn"};
    for (;;) {
        for (int i = 0; i < FLOW_SCENES; i++) {
            const unsigned int is = notify[i];
            if (is != was[i]) {
                was[i] = is;
                flow.note(what[i < 6 ? 0 : i == 6 ? 1 : i < FLOW_NOTIFY + 7 ? 2 : 3], i, int(is));
            }
        }
        sceKernelDelayThread(100);
    }
    return 0;
}

struct DisplayData {
    void *address;
    const volatile unsigned int *done; // null, or where the chip writes the number of the scene it has drawn
    uint32_t serial;                   // ... and the buffer's last scene's
    int before;                        // the buffer this one takes the screen from (on_screen's index); -1: not counted
    uint32_t vblank;                   // the game's vblank it was put on the screen at
    int size;                          // the size it was drawn at (SIZES)
    int world;                         // the size its world was drawn at
    int vblanks;                       // its time on the screen: 1 with pictures between, 2 while they rest
    int phys;                          // its own index
    uint64_t queued_us;                // when it was handed to the chip's queue (the performance recording)
};

// Each frame on the screen for as many of its vblanks as it was the game's: two, at 30 a second. The chip is done with a
// frame now a little before the screen's vblank and now a little after it, by how much there was to draw and by how
// the game's vblanks lie to the screen's, which a load or a menu moves; shown as it came, up to 10 frames in 25 stayed
// for one vblank or three with the game at its full speed, which is seen as shaking while the view moves. So a frame
// that is early waits here for its turn, counted from the frame before. One that is late is shown at once and the
// next are counted from it: the screen is then a vblank further behind the game, which is what takes up the next late
// one. When all of 128 frames had a vblank to spare, one of them is given back. Not while pictures between are made:
// each then has one vblank, and a buffer held here would count as the screen being behind (between_vsync).
// None are made either while no camera moves (someone spoken to, a lift waited for), nor at Frame Rate 30: from the first
// frame without one the frames are held, until a camera moves. It is then on the screen as long after its vblank as the ones
// with pictures were. (KF4_VITA_EVEN_STILL=N: from the Nth; 8 until 2026-12-24, and each short stop began with frames of one
// vblank and of three. 0: only while the pictures rest.)
// (KF4_VITA_EVEN=0: as they come.)
std::atomic<bool> flips_held{true};

struct FlipPace {
    bool any = false;
    uint32_t vblank = 0; // the game's vblank of the frame on the screen
    int count = 0;       // the screen's vblank it came on at
    int spare = 100, frames = 0;
    uint32_t last = 0; // the vblanks counted between the two frames before

    void wait(uint32_t next) {
        uint32_t apart = next - vblank;
        vblank = next;
        // (frames that take 28 ms and 38 in turns, a reflection drawn in every other one, are counted one vblank and three
        // apart, though each is two of the game's: half of this one's and the last one's together, so both get two. Some
        // seconds beside a still camera had each second frame stay for three. KF4_VITA_EVEN_PAIRS=0: as counted)
        static const bool pairs = !getenv("KF4_VITA_EVEN_PAIRS") || atoi(getenv("KF4_VITA_EVEN_PAIRS")) != 0;
        const uint32_t counted = apart;
        const bool held = flips_held.load(std::memory_order_relaxed);
        if (!held) {
            last = 0; // (pictures between are one apart: not to be reckoned with the frames after them)
        }
        if (pairs && (apart == 1 || apart == 3) && last >= 1 && last <= 3) { // (one that is two apart stays so)
            apart = (apart + last) / 2;
        }
        last = held ? counted : 0;
        flow.note("the pace: vblanks counted, held for", int(counted), int(apart));
        if (!any || apart == 0 || apart > 4 || !held) {
            any = true;
            spare = 100;
            frames = 0;
            return;
        }
        // (set now, it comes on at the vblank after this)
        int early = count + int(apart) - (sceDisplayGetVcount() + 1);
        spare = std::min(spare, early);
        if (++frames >= 128) {
            early -= spare > 0;
            spare = 100;
            frames = 0;
        }
        for (; early > 0 && early <= 4; early--) {
            sceDisplayWaitVblankStart();
        }
    }
    void shown() { count = sceDisplayGetVcount(); }
} flip_pace;

// KF4_VITA_TEAR=1, a measurement: is a buffer drawn into while it is on the screen? A thread on the third core reads
// 192 pixels of the buffer on the screen again and again, and counts the vblanks in which one of them changed while that
// buffer stayed there. (No picture written to a file shows this: those wait for the chip first.)
struct TearWatch {
    std::atomic<uint32_t> vblanks{0}, torn{0}, reads{0};
    std::atomic<uint32_t> vblank_us{0}; // when the screen's last vblank was
    std::atomic<uint32_t> held[5] = {}; // buffers by the screen's vblanks they stayed on it: 1, 2, 3, 4 and more
    uint32_t by_place[4][4] = {}; // the changed pixels, by their place on the screen: rows from the top
} tear_watch;

int tear_thread(SceSize, void *) {
    constexpr int ACROSS = 16, DOWN = 12;
    uint32_t seen[ACROSS * DOWN] = {};
    void *base = nullptr;
    int vblank = -1, since = -1;
    bool torn = false;
    for (;;) {
        SceDisplayFrameBuf on;
        memset(&on, 0, sizeof(on));
        on.size = sizeof(on);
        if (sceDisplayGetFrameBuf(&on, SCE_DISPLAY_SETBUF_IMMEDIATE) < 0 || !on.base) {
            sceKernelDelayThread(1000);
            continue;
        }
        uint32_t now[ACROSS * DOWN];
        for (int i = 0; i < ACROSS * DOWN; i++) {
            const int x = 8 + (i % ACROSS) * 63, y = 12 + (i / ACROSS) * 47;
            now[i] = static_cast<const volatile uint32_t *>(on.base)[y * int(on.pitch) + x];
        }
        SceDisplayFrameBuf after = on;
        sceDisplayGetFrameBuf(&after, SCE_DISPLAY_SETBUF_IMMEDIATE);
        const int count = sceDisplayGetVcount();
        if (count != vblank) {
            vblank = count;
            tear_watch.vblank_us.store(sceKernelGetProcessTimeLow());
            torn = false;
            tear_watch.vblanks.fetch_add(1);
        }
        if (after.base == on.base) {
            if (on.base != base) {
                if (since >= 0) {
                    tear_watch.held[std::min(std::max(count - since, 0), 4)].fetch_add(1);
                }
                since = count;
            }
            if (on.base == base) {
                bool changed = false;
                for (int i = 0; i < ACROSS * DOWN; i++) {
                    if (now[i] != seen[i]) {
                        changed = true;
                        tear_watch.by_place[i / ACROSS / 3][i % ACROSS / 4]++;
                    }
                }
                if (changed && !torn) {
                    torn = true;
                    tear_watch.torn.fetch_add(1);
                }
            }
            base = on.base;
            memcpy(seen, now, sizeof(seen));
            tear_watch.reads.fetch_add(1);
        }
        sceKernelDelayThread(200);
    }
    return 0;
}

// KF4_VITA_SHOTS=N,N,...: from each of these vblanks of the game on, the next SHOTS buffers put on the screen are copied
// as they are there, by the DMA controller while the game runs on (5 ms each), then written to the data folder as
// shot_<N>_<i>.raw (4 bytes a pixel, SCREEN_STRIDE across). --dump-frames waits for the chip first, and so shows
// nothing that depends on when things happen.
constexpr int SHOTS = 8;
std::atomic<uint64_t> shots_vblank{0};

int shots_thread(SceSize, void *) {
    const char *at = getenv("KF4_VITA_SHOTS");
    constexpr uint32_t BYTES = SCREEN_STRIDE * SCREEN_H * 4;
    SceUID uid = sceKernelAllocMemBlock("kf4_shots", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, (BYTES * SHOTS + 4095) & ~4095u, nullptr);
    void *memory = nullptr;
    if (uid < 0 || sceKernelGetMemBlockBase(uid, &memory) < 0) {
        fprintf(stderr, "[vita gs] no memory for the shots (0x%08x)\n", unsigned(uid));
        return 0;
    }
    while (at && *at) {
        const uint64_t from = strtoull(at, nullptr, 0);
        at = strchr(at, ',');
        at = at ? at + 1 : nullptr;
        while (shots_vblank.load() < from) {
            sceKernelDelayThread(1000);
        }
        void *last = nullptr;
        uint32_t when[SHOTS], took[SHOTS];
        bool whole[SHOTS];
        for (int i = 0; i < SHOTS;) {
            SceDisplayFrameBuf on;
            memset(&on, 0, sizeof(on));
            on.size = sizeof(on);
            sceDisplayGetFrameBuf(&on, SCE_DISPLAY_SETBUF_IMMEDIATE);
            // (KF4_VITA_SHOTS_ANY=1: the same buffer again too, every 50 ms: a screen that is drawn into in place)
            static const bool any = getenv("KF4_VITA_SHOTS_ANY") != nullptr;
            if (!on.base || (on.base == last && !any)) {
                sceKernelDelayThread(200);
                continue;
            }
            if (any && i > 0) {
                sceKernelDelayThread(50000);
            }
            last = on.base;
            when[i] = sceKernelGetProcessTimeLow();
            sceDmacMemcpy(static_cast<uint8_t *>(memory) + size_t(i) * BYTES, on.base, BYTES);
            took[i] = sceKernelGetProcessTimeLow() - when[i];
            SceDisplayFrameBuf after = on;
            sceDisplayGetFrameBuf(&after, SCE_DISPLAY_SETBUF_IMMEDIATE);
            whole[i] = after.base == on.base;
            i++;
        }
        for (int i = 0; i < SHOTS; i++) {
            char path[128];
            snprintf(path, sizeof(path), "ux0:data/holyland/shot_%llu_%d.raw", (unsigned long long)from, i);
            if (FILE *f = fopen(path, "wb")) {
                fwrite(static_cast<uint8_t *>(memory) + size_t(i) * BYTES, 1, BYTES, f);
                fclose(f);
            }
            fprintf(stderr, "[vita gs] shot %llu %d: %u us after the one before, copied in %u us, %s\n", (unsigned long long)from, i,
                    i ? when[i] - when[i - 1] : 0, took[i], whole[i] ? "on the screen throughout" : "left the screen meanwhile");
        }
    }
    sceKernelFreeMemBlock(uid);
    return 0;
}

// KF4_VITA_WATCH=N[,M]: from vblank N of the game (to M), every buffer put on the screen is copied as it is there and held
// against the one before: what changed for a frame and went back, which eight shots in a row can miss. A line for each
// change: the picture's average in 8 x 4 parts where it moved by more than a hundredth, and the shift by which the new
// picture is the old one best. For a screen that should stand still, a menu's.
int watch_thread(SceSize, void *) {
    const char *at = getenv("KF4_VITA_WATCH");
    char *end = nullptr;
    const uint64_t from = strtoull(at, &end, 0), to = end && *end == ',' ? strtoull(end + 1, nullptr, 0) : ~0ull;
    constexpr uint32_t BYTES = SCREEN_STRIDE * SCREEN_H * 4;
    constexpr int COLS = 8, ROWS = 4;
    SceUID uid = sceKernelAllocMemBlock("kf4_watch", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, (BYTES + 4095) & ~4095u, nullptr);
    void *memory = nullptr;
    if (uid < 0 || sceKernelGetMemBlockBase(uid, &memory) < 0) {
        fprintf(stderr, "[vita gs] no memory for the watch (0x%08x)\n", unsigned(uid));
        return 0;
    }
    // (every fourth line and pixel is enough for the averages; the shift is looked for on a patch at the middle left)
    constexpr int PX = 96, PY = 200, PW = 160, PH = 120;
    std::vector<uint8_t> patch(PW * PH), before(PW * PH);
    float mean[ROWS][COLS] = {}, last[ROWS][COLS] = {};
    void *shown = nullptr;
    int seen = 0, changes = 0;
    while (shots_vblank.load() < to) {
        if (shots_vblank.load() < from) {
            sceKernelDelayThread(1000);
            continue;
        }
        SceDisplayFrameBuf on;
        memset(&on, 0, sizeof(on));
        on.size = sizeof(on);
        sceDisplayGetFrameBuf(&on, SCE_DISPLAY_SETBUF_IMMEDIATE);
        if (!on.base || on.base == shown) {
            sceKernelDelayThread(200);
            continue;
        }
        shown = on.base;
        const uint64_t vblank = shots_vblank.load();
        sceDmacMemcpy(memory, on.base, BYTES);
        const uint32_t *px = static_cast<const uint32_t *>(memory);
        uint32_t sum[ROWS][COLS] = {};
        for (int y = 0; y < SCREEN_H; y += 4) {
            for (int x = 0; x < SCREEN_W; x += 4) {
                const uint32_t c = px[y * SCREEN_STRIDE + x];
                sum[y * ROWS / SCREEN_H][x * COLS / SCREEN_W] += (c & 0xFF) + (c >> 8 & 0xFF) + (c >> 16 & 0xFF);
            }
        }
        for (int y = 0; y < PH; y++) {
            for (int x = 0; x < PW; x++) {
                const uint32_t c = px[(PY + y) * SCREEN_STRIDE + PX + x];
                patch[y * PW + x] = uint8_t(((c & 0xFF) + (c >> 8 & 0xFF) + (c >> 16 & 0xFF)) / 3);
            }
        }
        bool moved = false;
        char line[512];
        int used = 0;
        for (int r = 0; r < ROWS; r++) {
            for (int c = 0; c < COLS; c++) {
                mean[r][c] = float(sum[r][c]) / float((SCREEN_W / COLS / 4) * (SCREEN_H / ROWS / 4) * 3);
                const float by = mean[r][c] - last[r][c];
                if (seen && fabsf(by) > 0.01f * std::max(last[r][c], 1.0f) && used < int(sizeof(line)) - 40) {
                    used += snprintf(line + used, sizeof(line) - size_t(used), " %d,%d:%.1f%+.2f", c, r, double(last[r][c]), double(by));
                    moved = true;
                }
            }
        }
        int best_x = 0, best_y = 0;
        uint32_t best = ~0u, still = 0;
        if (seen && memcmp(patch.data(), before.data(), patch.size()) != 0) {
            for (int dy = -2; dy <= 2; dy++) {
                for (int dx = -2; dx <= 2; dx++) {
                    uint32_t d = 0;
                    for (int y = 2; y < PH - 2; y++) {
                        for (int x = 2; x < PW - 2; x++) {
                            d += uint32_t(abs(int(patch[y * PW + x]) - int(before[(y - dy) * PW + x - dx])));
                        }
                    }
                    still = dx == 0 && dy == 0 ? d : still;
                    if (d < best) {
                        best = d, best_x = dx, best_y = dy;
                    }
                }
            }
            moved = true;
        }
        if (moved && changes++ < 400) {
            fprintf(stderr, "[vita gs] watch, vblank %llu: the patch moved by %d,%d (differs by %u, where it was by %u);%s\n",
                    (unsigned long long)vblank, best_x, best_y, best == ~0u ? 0 : best, still, used ? line : " no part's average");
        }
        memcpy(last, mean, sizeof(last));
        before.swap(patch);
        seen++;
    }
    fprintf(stderr, "[vita gs] watch: %d of %d pictures shown differed from the one before\n", changes, seen);
    sceKernelFreeMemBlock(uid);
    return 0;
}

// The pictures between's pace by the threads' own times (docs/port/VITA.md, "Rests by the threads' own times"): rests that
// begin when there is no room for the pictures and end when there is, and a size too big for the chip left at once.
// KF4_VITA_BETWEEN_ROOM=0: the rests by the clock alone and the sizes once a second, as it was (KF4_VITA_BETWEEN_OLD=1 too)
bool pace_by_room() {
    static const bool on = !getenv("KF4_VITA_BETWEEN_OLD") &&
                           (!getenv("KF4_VITA_BETWEEN_ROOM") || atoi(getenv("KF4_VITA_BETWEEN_ROOM")) != 0);
    return on;
}

// Dynamic resolution (docs/port/VITA.md, "Dynamic resolution"): the size the frames' worlds are drawn at, chosen from
// how many pictures the chip was late with in each second (with pictures between: --frame-rate 60), by the display's
// thread, and read by the renderer as each frame begins. KF4_VITA_DYNRES=0: always the whole size; KF4_VITA_SIZE=0, 1 or 2: always that size (SIZES), a test.
std::atomic<int> dynres_want{0};
std::atomic<uint64_t> dynres_steps_down{0}, dynres_steps_up{0}, dynres_pictures[NSIZES], dynres_busy_permille{0}, dynres_late_total{0};

// KF4_VITA_SIZE_LOG=1: what `seen` was told of each picture, said at the end (what a rule for the size would have done)
struct SizeLog {
    static constexpr uint32_t N = 1u << 16;
    uint32_t *at = nullptr; // (10 us waited: 12 bits; the size: 2; for two vblanks or more: 1; the vblank: 17)
    std::atomic<uint32_t> n{0};
    void add(uint64_t waited_us, int vblanks, int want) {
        static const bool on = getenv("KF4_VITA_SIZE_LOG") != nullptr;
        if (on && !at) {
            at = static_cast<uint32_t *>(calloc(N, 4));
        }
        if (at && n < N) {
            at[n] = uint32_t(std::min<uint64_t>(waited_us / 10, 4095)) | uint32_t(want & 3) << 12 | uint32_t(vblanks > 1) << 14 |
                    flow.vblank.load(std::memory_order_relaxed) << 15;
            n++;
        }
    }
    void print(FILE *out) const {
        for (uint32_t i = 0; at && i < n; i += 32) {
            fprintf(out, "[sizes] %u", i);
            for (uint32_t k = i; k < i + 32 && k < n; k++) {
                fprintf(out, " %x", at[k]);
            }
            fprintf(out, "\n");
        }
    }
} size_log;

std::atomic<uint32_t> ahead_waiting_us{0}; // (what the game named to be made ready and is not yet, about: vita_gs_ahead_waiting)

struct DynRes {
    int pictures = 0, late = 0, resting = 0, windows_calm = 0, windows_since_up = -1;
    int hold = 5; // (calm seconds before a bigger size is tried; twice as long after each try that was too much)
    int settle = 0; // (pictures of the size before still to come: not counted)

    // A picture about to go on the screen, all of it drawn or being drawn (it is queued once its last scene is ended):
    // how long the chip still took, from the picture before's turn on the screen. Late when that left it under 4 ms of
    // its vblank, or of its two while the pictures between rest: the chip, and nothing else, is what holds it back.
    void seen(uint64_t waited_us, int vblanks) {
        static const bool on = !getenv("KF4_VITA_SIZE") && (!getenv("KF4_VITA_DYNRES") || atoi(getenv("KF4_VITA_DYNRES")) != 0);
        static const bool at_once = pace_by_room();
        const bool late_now = waited_us + 4000 > uint64_t(16683 * vblanks);
        size_log.add(waited_us, vblanks, dynres_want.load(std::memory_order_relaxed));
        if (settle > 0) {
            settle--;
            dynres_late_total.fetch_add(late_now, std::memory_order_relaxed);
            return;
        }
        // (one that took the chip more than its whole time counts as two; one that took half as long again is enough alone,
        // and for the smallest size: a heavy view come upon at the whole size had a dozen frames of 65 to 75 ms, the size
        // going down a step for each three late. KF4_VITA_SIZE_FAST=0: as it was)
        static const bool fast = at_once && (!getenv("KF4_VITA_SIZE_FAST") || atoi(getenv("KF4_VITA_SIZE_FAST")) != 0);
        const bool far_too_much = fast && waited_us * 2 > uint64_t(16683 * vblanks) * 3;
        const bool missed = waited_us > uint64_t(16683 * vblanks);
        // (from the middle size on only those count that the chip did miss their vblank with, and two of them: most that came
        // close to it did as often at the smallest size, by how the pictures lay to the screen, and half of a session was
        // drawn at it. KF4_VITA_SIZE_LAST=0: as before)
        static const bool last = fast && (!getenv("KF4_VITA_SIZE_LAST") || atoi(getenv("KF4_VITA_SIZE_LAST")) != 0);
        const bool middle = last && dynres_want.load(std::memory_order_relaxed) == NSIZES - 2;
        late += far_too_much ? 3 : fast && missed ? 2 : late_now && !middle;
        dynres_late_total.fetch_add(late_now, std::memory_order_relaxed);
        if (!on) {
            late = 0;
            return;
        }
        resting += vblanks > 1 && port_frame_interp(); // (at Frame Rate 30 two is what there always is)
        int want = dynres_want.load(std::memory_order_relaxed);
        // (the third late picture says what the second's end would: a size up that was too much held every second frame
        // for 59 ms until then, and the second it took had the pictures between rest for two more)
        if (++pictures < 60 && !(at_once && late >= 3 && want < NSIZES - 1)) {
            return;
        }
        dynres_busy_permille.store(uint64_t(late), std::memory_order_relaxed);
        if (windows_since_up >= 0) {
            windows_since_up++;
        }
        if (late >= 3 && want < NSIZES - 1) {
            want = far_too_much ? NSIZES - 1 : want + 1;
            dynres_steps_down.fetch_add(1, std::memory_order_relaxed);
            if (windows_since_up >= 0 && windows_since_up <= 2) {
                hold = std::min(hold * 2, 60); // (the size up just tried was too much)
            }
            windows_since_up = -1;
            windows_calm = 0;
            settle = at_once ? 8 : 0;
        } else if (late == 0 && resting < pictures / 2 && want > 0 && ++windows_calm >= hold) {
            want--; // (tried while the pictures between are drawn: then the chip has a vblank for each)
            dynres_steps_up.fetch_add(1, std::memory_order_relaxed);
            windows_since_up = 0;
            windows_calm = 0;
        } else if (late != 0) {
            windows_calm = 0;
        }
        if (windows_since_up > 10) {
            hold = 5; // (a size up that held ten seconds: the next try is soon again)
            windows_since_up = -1;
        }
        dynres_want.store(want, std::memory_order_relaxed);
        pictures = late = resting = 0;
    }
} dynres;

// A picture drawn at a smaller size (SIZES[size], in the top left of a buffer SCREEN_STRIDE across) as the whole
// size's, as the display shows it: scaled up, each pixel of `out` (out_stride pixels across) the four nearest blended
void upscale(const uint8_t *pixels, int size, uint32_t *out, size_t out_stride) {
    const uint32_t *in = reinterpret_cast<const uint32_t *>(pixels);
    const uint32_t w = SIZES[size].w, h = SIZES[size].h;
    for (uint32_t y = 0; y < SCREEN_H; y++) {
        const float fy = std::max(0.0f, (float(y) + 0.5f) * float(h) / float(SCREEN_H) - 0.5f);
        const uint32_t y0 = std::min(uint32_t(fy), h - 1), y1 = std::min(y0 + 1, h - 1);
        const uint32_t ty = uint32_t((fy - float(y0)) * 256.0f);
        for (uint32_t x = 0; x < SCREEN_W; x++) {
            const float fx = std::max(0.0f, (float(x) + 0.5f) * float(w) / float(SCREEN_W) - 0.5f);
            const uint32_t x0 = std::min(uint32_t(fx), w - 1), x1 = std::min(x0 + 1, w - 1);
            const uint32_t tx = uint32_t((fx - float(x0)) * 256.0f);
            const uint32_t a = in[y0 * SCREEN_STRIDE + x0], b = in[y0 * SCREEN_STRIDE + x1];
            const uint32_t c = in[y1 * SCREEN_STRIDE + x0], d = in[y1 * SCREEN_STRIDE + x1];
            uint32_t r = 0;
            for (int k = 0; k < 32; k += 8) {
                const uint32_t top = ((a >> k & 0xFF) * (256 - tx) + (b >> k & 0xFF) * tx) >> 8;
                const uint32_t bottom = ((c >> k & 0xFF) * (256 - tx) + (d >> k & 0xFF) * tx) >> 8;
                r |= ((top * (256 - ty) + bottom * ty) >> 8) << k;
            }
            out[size_t(y) * out_stride + x] = r;
        }
    }
}

// ---- The performance recording (the System menu's Extras: Record Session; docs/port/VITA.md, "The
// times") ---------------------------------------------------------------------------------------------------------
// While it is on, each vblank's line goes into ux0:data/holyland/perf/perf_<date>_<time>.csv: how long the vblank was,
// what the game's thread, the DMA thread and the chip took, the draws, the uploads, the disc's reading, the size the
// world was drawn at, the map and where the player stood and faced. The renderer's thread puts each into a ring; a
// thread of its own, low and on the third core, writes them out twice a second, so the memory card is never waited on.
std::atomic<uint32_t> rec_chip_us{0}; // (the longest the display waited for the chip to finish a picture, this vblank)
std::atomic<uint32_t> rec_screen_us{0}; // (the longest a picture took from the chip's queue to the screen's callback)

struct RecLine {
    uint32_t us, vblank_us, game_us, dma_us, chip_us, screen_us, disc_us;
    uint32_t draws, triangles, uploads, upload_kb, resets, between, vblank, waited_us, rest;
    uint32_t stayed, flips; // (the screen's vblanks the picture that stayed longest was on it, and the pictures put there)
    uint8_t flipped, size, mhz_div4, pad;
    int16_t map;
    float x, z, heading;
};
constexpr uint32_t REC_RING = 8192;
RecLine rec_ring[REC_RING];
std::atomic<uint32_t> rec_put{0}, rec_got{0};
std::atomic<uint32_t> rec_vblank{0};
std::atomic<int> rec_on{0}; // 1: asked for; the writer opens the file and closes it when it goes to 0
SceUID rec_thread = -1;

// What the Vita's own processors did since the last time, into the recording as a line of its own ("# cpu"): of each core
// the part of the time nothing ran and its changes of thread; the DMA thread's own time on one; the clocks. Runs of the
// same session have been a third slower for half a minute, all threads alike (2026-12-24)
std::atomic<int> rec_dma_thread{-1};

void rec_cpu_line(FILE *f) {
    static SceKernelSystemInfo was;
    static uint64_t was_at, was_ran;
    SceKernelSystemInfo now;
    SceKernelThreadInfo thread;
    memset(&now, 0, sizeof(now));
    now.size = sizeof(now);
    if (sceKernelGetSystemInfo(&now) < 0) {
        return;
    }
    memset(&thread, 0, sizeof(thread));
    thread.size = sizeof(thread);
    const int id = rec_dma_thread.load(std::memory_order_relaxed);
    const uint64_t at = now_us(), ran = id >= 0 && sceKernelGetThreadInfo(id, &thread) >= 0 ? thread.runClocks : 0;
    if (was_at != 0 && at > was_at) {
        const double took = double(at - was_at);
        fprintf(f, "# cpu vblank %u idle%%", rec_vblank.load(std::memory_order_relaxed));
        for (int i = 0; i < 4; i++) {
            fprintf(f, " %.0f", 100.0 * double(now.cpuInfo[i].idleClock - was.cpuInfo[i].idleClock) / took);
        }
        fprintf(f, " switches");
        for (int i = 0; i < 4; i++) {
            fprintf(f, " %u", now.cpuInfo[i].threadSwitchCount - was.cpuInfo[i].threadSwitchCount);
        }
        fprintf(f, " dma%% %.0f core %d mhz %d %d %d\n", 100.0 * double(ran - was_ran) / took, thread.lastExecutedCpuId, scePowerGetArmClockFrequency(),
                scePowerGetBusClockFrequency(), scePowerGetGpuClockFrequency());
    }
    was = now;
    was_at = at;
    was_ran = ran;
}

int rec_writer(SceSize, void *) {
    FILE *f = nullptr;
    char path[256];
    for (;;) {
        sceKernelDelayThread(500000);
        const bool on = rec_on.load(std::memory_order_acquire) != 0;
        if (on && !f) {
            const char *session = port_session_folder();
            sceIoMkdir(PORT_VITA_DATA "/perf", 0777);
            SceDateTime t;
            sceRtcGetCurrentClockLocalTime(&t);
            snprintf(path, sizeof(path), PORT_VITA_DATA "/perf/perf_%04d%02d%02d_%02d%02d%02d.csv", t.year, t.month, t.day,
                     t.hour, t.minute, t.second);
            if (session) {
                snprintf(path, sizeof(path), "%s/perf.csv", session);
            }
            f = fopen(path, "w");
            if (f) {
                fprintf(stderr, "[vita gs] recording the performance into %s\n", path);
                fprintf(f, "ms,frame_ms,shown,game_ms,dma_ms,chip_ms,to_screen_ms,disc_ms,draws,triangles,uploads,new_texture_kb,resets,"
                           "between,size,mhz,map,x,z,heading,vblank,waited_ms,rest,stayed,flips\n");
                rec_got.store(rec_put.load(std::memory_order_acquire), std::memory_order_relaxed);
            }
        }
        if (f) {
            uint32_t got = rec_got.load(std::memory_order_relaxed);
            const uint32_t put = rec_put.load(std::memory_order_acquire);
            if (put - got > REC_RING) {
                fprintf(f, "# %u lines lost\n", put - got - REC_RING);
                got = put - REC_RING;
            }
            for (; got != put; got++) {
                const RecLine &r = rec_ring[got % REC_RING];
                fprintf(f, "%.1f,%.2f,%u,%.2f,%.2f,%.2f,%.2f,%.2f,%u,%u,%u,%u,%u,%u,%u,%u,%d,%.0f,%.0f,%.3f,%u,%.2f,%u,%u,%u\n", r.us / 1000.0,
                        r.vblank_us / 1000.0, r.flipped, r.game_us / 1000.0, r.dma_us / 1000.0, r.chip_us / 1000.0,
                        r.screen_us / 1000.0, r.disc_us / 1000.0, r.draws, r.triangles, r.uploads, r.upload_kb, r.resets, r.between, r.size,
                        r.mhz_div4 * 4u, r.map, r.x, r.z, r.heading, r.vblank, r.waited_us / 1000.0, r.rest, r.stayed, r.flips);
            }
            rec_got.store(got, std::memory_order_relaxed);
            rec_cpu_line(f);
            if (!on) {
                fclose(f);
                f = nullptr;
                fprintf(stderr, "[vita gs] the performance recording ended: %s\n", path);
            } else {
                fflush(f);
            }
        }
    }
    return 0;
}

std::atomic<uint32_t> rec_stayed{0}, rec_flips{0}; // (RecLine::stayed, flips)

void display_callback(const void *data) {
    const DisplayData *d = static_cast<const DisplayData *>(data);
    const uint64_t wait_from = now_us();
    {
        const uint32_t took = uint32_t(std::min<uint64_t>(wait_from - d->queued_us, 1000000));
        uint32_t most = rec_screen_us.load(std::memory_order_relaxed);
        while (took > most && !rec_screen_us.compare_exchange_weak(most, took, std::memory_order_relaxed)) {
        }
    }
    for (int i = 0; d->done && i < 3000 && int32_t(*d->done - d->serial) < 0; i++) {
        sceKernelDelayThread(100); // (its last scene is still being drawn)
    }
    if (d->done) {
        flow.note("the chip is done with", d->phys, d->before);
        const uint64_t waited = now_us() - wait_from;
        dynres.seen(waited, d->vblanks);
        uint32_t most = rec_chip_us.load(std::memory_order_relaxed);
        while (waited > most && !rec_chip_us.compare_exchange_weak(most, uint32_t(waited), std::memory_order_relaxed)) {
        }
    }
    if (d->world >= 0 && d->world < NSIZES) {
        dynres_pictures[d->world].fetch_add(1, std::memory_order_relaxed);
    }
    static const bool even = !port_options.fast && (!getenv("KF4_VITA_EVEN") || atoi(getenv("KF4_VITA_EVEN")) != 0);
    if (even) {
        flip_pace.wait(d->vblank);
    }
    SceDisplayFrameBuf buffer;
    memset(&buffer, 0, sizeof(buffer));
    buffer.size = sizeof(buffer);
    buffer.base = d->address;
    buffer.pitch = SCREEN_STRIDE;
    buffer.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    buffer.width = SIZES[d->size].w; // (a smaller picture the display scales up to the screen)
    buffer.height = SIZES[d->size].h;
    sceDisplaySetFrameBuf(&buffer, SCE_DISPLAY_SETBUF_NEXTFRAME);
    port_vita_flips++; // (the freeze watch's beat, port/platform/vita.c)
    // (the screen takes the buffer at its next vblank, not now, and the one before is drawn into again as soon as this
    // returns: without the wait the next frame was drawn over the one still shown, for up to a vblank. How much of it
    // showed was how the game's vblanks lay to the screen's, which a load moves: docs/port/VITA.md, "Drawn over while it
    // was shown". KF4_VITA_FLIP_WAIT=0: without it, as it was. Nor in a --fast run, whose screen nobody watches.)
    static const bool waits = !port_options.fast && (!getenv("KF4_VITA_FLIP_WAIT") || atoi(getenv("KF4_VITA_FLIP_WAIT")) != 0);
    if (waits) {
        sceDisplayWaitVblankStart();
    }
    flip_pace.shown();
    {
        static int before = 0;
        const uint32_t stayed = uint32_t(flip_pace.count - before);
        before = flip_pace.count;
        uint32_t most = rec_stayed.load(std::memory_order_relaxed);
        while (stayed > most && !rec_stayed.compare_exchange_weak(most, stayed, std::memory_order_relaxed)) {
        }
        rec_flips.fetch_add(1, std::memory_order_relaxed);
    }
    flow.note("on the screen, instead of", d->phys, d->before);
    if (d->before >= 0) {
        on_screen[d->before].fetch_sub(1);
        display_queued.fetch_sub(1);
    }
}

// A register write of a run, sorted once when its mesh is made (Renderer::put_ops): most are registers the front end
// stores as they are, and writing one of those through it was five calls deep (the write, its switch, the store,
// the event, what the event does) for what is a compare and a store. STATE: one the renderer's set-ups read
// (state_register), QUIET: any other stored as it is, PRIM, and SLOW: the rest, written as before (TEX0 and TEX2,
// which load a palette, and what a model's list should never hold).
// FOGCOL_OF_DRAW: FOGCOL written with the draw's own (a kept list of meshes out of view, DrawList).
enum : uint32_t { OP_STATE, OP_QUIET, OP_PRIM, OP_SLOW, OP_FOGCOL_OF_DRAW };
struct RegOp {
    uint64_t value;
    uint32_t address, kind;
    bool operator==(const RegOp &o) const { return value == o.value && address == o.address && kind == o.kind; }
};

// The runs' and meshes' lists of writes, each kept once and side by side: the runs of one material have the same
// list, and a map's few hundred materials' lists stay in the CPU's cache where each run's own copy did not (a Vita
// reads memory that is not in its cache in a quarter of a microsecond).
struct OpSpan {
    uint32_t at = 0, count = 0;
};
struct OpPool {
    std::vector<RegOp> ops;
    std::unordered_map<uint64_t, std::vector<OpSpan>> spans;

    OpSpan keep(const std::vector<RegOp> &list) {
        uint64_t h = 0x9E3779B97F4A7C15ull;
        for (const RegOp &op : list) {
            h = mix(mix(h, op.value), uint64_t(op.address) | uint64_t(op.kind) << 32);
        }
        std::vector<OpSpan> &same = spans[h];
        for (const OpSpan &span : same) {
            if (span.count == list.size() && std::equal(list.begin(), list.end(), ops.begin() + span.at)) {
                return span;
            }
        }
        OpSpan span{uint32_t(ops.size()), uint32_t(list.size())};
        ops.insert(ops.end(), list.begin(), list.end());
        same.push_back(span);
        return span;
    }
};

// The registers a draw's set-up reads: one written with a new value ends the batch of primitives being gathered
inline bool state_register(uint32_t address) {
    switch (address) {
    case gs_reg::tex0_1: case gs_reg::tex0_2: case gs_reg::tex1_1: case gs_reg::tex1_2: case gs_reg::clamp_1:
    case gs_reg::clamp_2: case gs_reg::xyoffset_1: case gs_reg::xyoffset_2: case gs_reg::alpha_1:
    case gs_reg::alpha_2: case gs_reg::test_1: case gs_reg::test_2: case gs_reg::frame_1: case gs_reg::frame_2:
    case gs_reg::zbuf_1: case gs_reg::zbuf_2: case gs_reg::fogcol: case gs_reg::texa: case gs_reg::prmodecont:
    case gs_reg::prmode: case gs_reg::scissor_1: case gs_reg::scissor_2: case gs_reg::fba_1: case gs_reg::fba_2:
        return true;
    default:
        return false;
    }
}

inline void add_op(std::vector<RegOp> &ops, uint64_t address, uint64_t value) {
    const uint32_t a = uint32_t(address);
    switch (a) {
    case gs_reg::texflush:
    case 0x0F: // NOP
        return; // (GifFrontEnd::write_register: nothing)
    case gs_reg::prim:
        ops.push_back(RegOp{value, a, OP_PRIM});
        return;
    case gs_reg::xyzf2: case gs_reg::xyz2: case gs_reg::xyzf3: case gs_reg::xyz3: case gs_reg::rgbaq: case gs_reg::st:
    case gs_reg::uv: case gs_reg::fog: case gs_reg::tex0_1: case gs_reg::tex0_2: case gs_reg::tex2_1: case gs_reg::tex2_2:
    case gs_reg::native_draw: case gs_reg::upload_again: case gs_reg::known_upload: case gs_reg::frame_mark:
    case gs_reg::widescreen: case gs_reg::signal: case gs_reg::finish: case gs_reg::label: case gs_reg::trxdir:
    case gs_reg::hwreg:
        ops.push_back(RegOp{value, a, OP_SLOW});
        return;
    default:
        ops.push_back(RegOp{value, a, a > 0xFF ? OP_SLOW : state_register(a) ? OP_STATE : OP_QUIET});
        return;
    }
}

struct Run {
    uint32_t batch = 0;                  // its first batch, whose A+D writes and PRIM are every batch's of the run
    uint32_t first_index = 0, index_count = 0;
    // (what its first pass writes before it is drawn: its batch's A+D writes then its PRIM, sorted, in the pool;
    // whether the draw's FOGCOL comes first; the count of the A+D writes; and where its set-up was last found
    // among the kept ones, Renderer::setup_of)
    OpSpan ops;
    uint32_t ad_count = 0;
    uint16_t prim = 0;
    bool fogcol = false;
    mutable uint16_t kept = 0;
    // (a skinned model's shine, drawn over its first pass: that pass's writes and set-up)
    bool sphere = false;
    OpSpan ops2;
    uint32_t ad2_count = 0;
    mutable uint16_t kept2 = 0;
    uint8_t amin = 255, amax = 0; // the least and the most of its vertices' alphas (a mesh of program 0x000)
    // The box around its vertices in the mesh's own space, one for each matrix set its vertices use (sets' bits; a
    // mesh of program 0x000 has the first alone): least x, y, z then most while it is made, its middle then half
    // its size once the mesh is finished (centred). w: its vertices' w (1 for the maps', 16 for the effects'). Not
    // cullable: vertices whose w are not all the same.
    float box[2][6] = {{0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0}};
    float w = 0.0f;
    uint8_t sets = 0;
    bool cullable = true;

    void add_w(float vw) {
        if (w == 0.0f) {
            w = vw;
        }
        cullable = cullable && vw == w && vw > 0.0f;
    }

    void add(int set, float x, float y, float z) {
        float *b = box[set];
        if (!(sets & (1 << set))) {
            sets |= uint8_t(1 << set);
            b[0] = b[3] = x;
            b[1] = b[4] = y;
            b[2] = b[5] = z;
            return;
        }
        b[0] = std::min(b[0], x);
        b[1] = std::min(b[1], y);
        b[2] = std::min(b[2], z);
        b[3] = std::max(b[3], x);
        b[4] = std::max(b[4], y);
        b[5] = std::max(b[5], z);
    }
};

// least and most to middle and half size
inline void centred(float box[6]) {
    for (int i = 0; i < 3; i++) {
        float least = box[i], most = box[i + 3];
        box[i] = (least + most) * 0.5f;
        box[i + 3] = (most - least) * 0.5f;
    }
}

// box (middle and half size) made to reach around another too, by no less than either reaches
inline void around(float box[6], const float other[6]) {
    for (int i = 0; i < 3; i++) {
        const float least = std::min(box[i] - box[i + 3], other[i] - other[i + 3]);
        const float most = std::max(box[i] + box[i + 3], other[i] + other[i + 3]);
        box[i] = (least + most) * 0.5f;
        box[i + 3] = (most - least) * 0.5f;
        while (box[i] - box[i + 3] > least || box[i] + box[i + 3] < most) {
            box[i + 3] = std::nextafter(box[i + 3], std::numeric_limits<float>::infinity());
        }
    }
}

// The edges of the view as planes in a mesh's own space, for a vertex matrix and a window on the GS's screen
// (Renderer::view_planes): a point p of the mesh is inside plane k when n[k].xyz . p + n[k].w is 0 or more. The
// four sides of the window, then the eye's own plane (w above 0). a: the planes' normals without their signs.
struct ViewPlanes {
    float n[5][4] = {}, a[5][3] = {};
    uint64_t offsets[2] = {~uint64_t(0), ~uint64_t(0)}; // the XYOFFSETs the window was made from
    float sizes[4] = {};                                // and the two contexts' buffers' sizes
    // (both contexts drawing into a frame of the screen's size, whose FRAMEs and count of lines were these: the
    // sizes are the same while they are)
    bool screens = false;
    uint64_t frames[2] = {};
    float lines = 0.0f;

    // a box (middle, half size) of points whose w is w, wholly outside one of the planes: nothing of it is in the view
    // (The five planes at once with NEON took as long on a Vita as this does: the time is in reaching the box.)
    bool outside(const float box[6], float w) const {
        for (int k = 0; k < 5; k++) {
            if (n[k][0] * box[0] + n[k][1] * box[1] + n[k][2] * box[2] + n[k][3] * w + a[k][0] * box[3] + a[k][1] * box[4] +
                    a[k][2] * box[5] < 0.0f) {
                return true;
            }
        }
        return false;
    }
};

struct GpuMesh {
    bool ok = false;
    uint8_t *vertices = nullptr;
    uint16_t *indices = nullptr;
    uint32_t vertex_bytes = 0, index_bytes = 0;
    uint32_t used = 0; // the scene it was last asked for in, or a kept list with it (Renderer::models_let_go)
    std::vector<Run> runs;
    // For a mesh wholly out of view (draw_native, draw_skinned): the boxes around all its runs', and what its runs'
    // register writes leave behind, as register and value pairs: every write to TEX0, TEX2 and TEXCLUT in order (a
    // palette load depends on the ones before it) but a repeat of the one before, then the last value of each other
    // register. fogcol: a run writes the draw's FOGCOL first.
    float box[2][6] = {{0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0}};
    float w = 0.0f;
    uint8_t sets = 0;
    bool cullable = true, fogcol = false;
    OpSpan net;
    uint32_t net_count = 0;

    void finish(const RdMeshData &m, OpPool &pool) {
        std::vector<uint64_t> textures, others;
        std::vector<RegOp> list;
        auto write = [&](uint64_t reg, uint64_t value) {
            if (reg == gs_reg::tex0_1 || reg == gs_reg::tex0_2 || reg == gs_reg::tex2_1 || reg == gs_reg::tex2_2 ||
                reg == gs_reg::texclut) {
                size_t n = textures.size();
                if (n < 2 || textures[n - 2] != reg || textures[n - 1] != value) {
                    textures.push_back(reg);
                    textures.push_back(value);
                }
                return;
            }
            for (size_t i = 0; i < others.size(); i += 2) {
                if (others[i] == reg) {
                    others[i + 1] = value;
                    return;
                }
            }
            others.push_back(reg);
            others.push_back(value);
        };
        for (Run &run : runs) {
            const RdBatch &b = m.batches[run.batch];
            fogcol = fogcol || b.start != RD_PROGRAM_CONTINUE;
            run.fogcol = b.start != RD_PROGRAM_CONTINUE;
            run.prim = uint16_t((b.tag[0] >> 47) & 0x7FF);
            run.ad_count = uint32_t(b.ad.size() / 2);
            list.clear();
            for (size_t i = 0; i + 1 < b.ad.size(); i += 2) {
                write(b.ad[i], b.ad[i + 1]);
                add_op(list, b.ad[i], b.ad[i + 1]);
            }
            write(gs_reg::prim, (b.tag[0] >> 47) & 0x7FF);
            add_op(list, gs_reg::prim, run.prim);
            run.ops = pool.keep(list);
            run.sphere = b.sphere;
            if (b.sphere) {
                list.clear();
                for (size_t i = 0; i + 1 < b.ad2.size(); i += 2) {
                    write(b.ad2[i], b.ad2[i + 1]);
                    add_op(list, b.ad2[i], b.ad2[i + 1]);
                }
                write(gs_reg::prim, (b.tag2[0] >> 47) & 0x7FF);
                add_op(list, gs_reg::prim, (b.tag2[0] >> 47) & 0x7FF);
                run.ops2 = pool.keep(list);
                run.ad2_count = uint32_t(b.ad2.size() / 2);
            }
            if (w == 0.0f) {
                w = run.w;
            }
            cullable = cullable && run.cullable && run.w == w;
            for (int set = 0; set < 2; set++) {
                if (!(run.sets & (1 << set))) {
                    continue;
                }
                float *to = box[set];
                const float *from = run.box[set];
                if (!(sets & (1 << set))) {
                    sets |= uint8_t(1 << set);
                    memcpy(to, from, sizeof(box[set]));
                    continue;
                }
                for (int i = 0; i < 3; i++) {
                    to[i] = std::min(to[i], from[i]);
                    to[i + 3] = std::max(to[i + 3], from[i + 3]);
                }
            }
        }
        for (int set = 0; set < 2; set++) {
            centred(box[set]);
            for (Run &run : runs) {
                centred(run.box[set]);
            }
        }
        textures.insert(textures.end(), others.begin(), others.end());
        net_count = uint32_t(textures.size() / 2);
        list.clear();
        for (size_t i = 0; i + 1 < textures.size(); i += 2) {
            add_op(list, textures[i], textures[i + 1]);
        }
        net = pool.keep(list);
    }
};

// A native draw's meshes, kept from the last time the same ones were drawn together (Renderer::list_of): a model
// part's are the same frame after frame. With them, what the draw needs of each without reading the mesh's own
// memory, and, when every one can be left out by its box (whole), the box around them all and what they all leave
// in the registers (GpuMesh::net's making, over them all): a part wholly out of view costs one test and one list.
struct ListMesh {
    GpuMesh *g = nullptr; // (null: a mesh of another format, refused)
    // (the mesh's own, here side by side for the draw's test of each: its box, w and net writes)
    bool ok = false, cullable = false, fogcol = false;
    float box[6] = {0, 0, 0, 0, 0, 0}, w = 0.0f;
    OpSpan net;
    uint32_t net_count = 0;
};
// Once a list has been drawn a while its meshes are also kept as one (Renderer::merge_list). The game cuts a wall
// into blocks of about fifteen triangles, what VU1's memory takes, each a mesh here, and nearly all write the same
// registers as the one before: 85% of the draw calls for map 0's walls had the set-up of the call before. A stretch is
// blocks one after the other that write the same registers, so that one set-up and one draw are all of theirs; its
// pieces are what is tested for being out of view, some blocks each.
struct Piece {
    float box[6] = {0, 0, 0, 0, 0, 0};
    uint32_t first_index = 0, index_count = 0;
};
struct Stretch {
    Run run; // (its first block's, with the alphas of all)
    uint32_t first_piece = 0, pieces = 0, blocks = 0;
};
constexpr uint32_t PIECE_INDICES = 128 * 3; // (a piece is closed when it has this many)
constexpr uint32_t MERGE_AFTER = 20;        // the times a list is drawn before it is merged
constexpr uint32_t MERGES_A_SCENE = 4;
// (kept by its meshes' numbers until the chip's memory is let go: a list let go and made again finds its own)
struct Merged {
    std::vector<uint64_t> ids;
    bool ok = false; // false: merging saves no draw
    const uint8_t *vertices = nullptr; // in the chip's memory
    const uint16_t *indices = nullptr;
    uint32_t vertex_bytes = 0, index_bytes = 0, used = 0; // (as GpuMesh's)
    std::vector<Stretch> stretches;
    std::vector<Piece> pieces;
};

struct DrawList {
    bool valid = false, whole = false, shadow = false;
    uint32_t drawn = 0;             // the times it was asked for, until it is merged or cannot be
    const Merged *merged = nullptr; // its meshes as one, or null
    uint32_t used = 0; // the scene it was last asked for in
    uint32_t told = 0; // (a shadow) the scene its box was last told in (tell_box)
    std::vector<std::shared_ptr<const RdMeshData>> meshes; // (held: their addresses are theirs while they are)
    std::vector<ListMesh> gpu;
    float box[6] = {0, 0, 0, 0, 0, 0}, w = 0.0f;
    OpSpan net;
    uint32_t net_count = 0, culled = 0, refused = 0;
};

// A skinned model's part, its meshes as one (Renderer::skin_list_of; docs/port/VITA.md, "A creature's part in a few
// draws"): the batches whose set-ups are the same drawn together, the first passes' before the shines'
struct SkinGroup {
    OpSpan ops; // every register the list's batches had written by then that the set-up reads, then the PRIM
    uint16_t prim = 0;
    bool shine = false;
    mutable uint16_t kept = 0;
    uint32_t first_index = 0, index_count = 0, batches = 0;
    uint32_t base = 0;         // (a shine) the group of the first passes it is over; else itself
    mutable bool soft = false; // seen through in places, as of its last set-up (soft_group)
    float box[2][6] = {{0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0}};
    uint8_t sets = 0;
};
struct SkinList {
    bool valid = false, ok = false; // (ok: drawn as one; else mesh by mesh)
    uint32_t used = 0, hash = 0;    // the scene it was last asked for in; its meshes' (skin_list_of)
    uint32_t told = 0;              // the scene its box was last told in (tell_box)
    std::vector<std::shared_ptr<const RdMeshData>> meshes;
    uint8_t *vertices = nullptr;
    uint16_t *indices = nullptr;
    uint32_t vertex_bytes = 0, index_bytes = 0;
    std::vector<SkinGroup> groups;
    // The groups as they are drawn: those nothing is seen through, their shines, then the others in the model's own
    // order, each with its shine (a beard's edge, drawn before the face behind it, had the wall behind the head in it)
    std::vector<uint8_t> order; // (empty: not known yet which are)
    float box[2][6] = {{0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0}}, w = 0.0f;
    uint8_t sets = 0;
    bool fogcol = false;
    OpSpan net; // what the list leaves in the registers
    uint32_t net_count = 0;
};

// A set-up kept (Renderer::setup_of), with what it was made from: the registers a set-up reads, the PRIM in effect,
// the lines of the frame, the palette loaded
struct Kept {
    bool valid = false, indexed = false;
    uint32_t prim = 0, bound_serial = 0, used = 0; // (used: the scene it was last asked for in)
    float lines = 0.0f;
    uint64_t clut_id = 0;
    uint64_t regs[12] = {};
    Setup s;
};

struct Counts {
    uint64_t skin_lists_made = 0, skin_lists_left = 0, skin_groups = 0, skin_batches = 0;
    uint64_t redrawn = 0; // (frames shown that were drawn into the buffer on the screen: vsync)
    uint64_t world_scaled = 0; // (dynamic resolution: worlds drawn smaller scaled up into their frames)
    uint64_t scenes = 0, shown = 0, draws = 0, runs = 0, triangles = 0, prim_batches = 0, prims = 0;
    uint64_t meshes = 0, mesh_bytes = 0, meshes_refused = 0, textures = 0, texture_bytes = 0, palettes = 0, resets = 0;
    uint64_t cld[8] = {}, clut_unnamed = 0, uploads_unnamed = 0;
    uint64_t clut_again = 0, bind_fast = 0, clut_late = 0, ad_writes = 0;
    uint64_t uploads_parts = 0;
    uint64_t copies = 0, copies_unnamed = 0, copies_same = 0;
    uint64_t runs_seen = 0, runs_empty = 0, bind_misses = 0, straight = 0, straight_not = 0, straight_looks = 0, clut_straight = 0, clut_loads = 0, uploads_all = 0, vertex_uniforms = 0, uploads_same = 0, frame_source = 0, no_texture = 0, never = 0, other_target = 0, lost = 0, points_lines = 0, frame_uploads = 0, surface_reads = 0, surface_copies = 0, snapshots = 0, held = 0, ripples = 0, gs_strips = 0, reflection_skipped = 0, mirror_cuts = 0, mirror_draws = 0, mirror_out = 0, mirror_made = 0, mirror_kept = 0, mirror_dead = 0, mirror_behind = 0, vis_none = 0, vis_passed = 0, vis_hidden = 0, vis_out = 0, ripples_culled = 0, uploads_kept = 0, frame_pictures = 0, movie_pictures = 0, resets_forced = 0, frame_copies_lost = 0, scenes_refused = 0, heap_resets = 0;
    uint64_t occl_asked = 0, occl_answers = 0, occl_hidden = 0, occl_skipped = 0, occl_boxes = 0, occl_shadows = 0, occl_spoiled = 0;
    uint64_t alpha_tests_other = 0, flat = 0, shader_misses = 0;
    uint64_t self_products = 0, self_products_none = 0; // (add_primitive: the menus' brightness)
    uint64_t us_scene_gpu = 0, scene_gpu_n = 0; // (KF4_VITA_SCENE_TIME: the chip's time for the screens' scenes)
    uint64_t us_small_gpu = 0, small_gpu_n = 0; // (and for the game's own buffers': the reflection's, at maps 8, 9 and 14)
    uint64_t us_world_gpu = 0, world_gpu_n = 0, us_rest_gpu = 0, rest_gpu_n = 0; // (and of those: a world drawn smaller, the rest)
    uint64_t meshes_ahead = 0, textures_ahead = 0, textures_ahead_left = 0;
    uint64_t effects_together = 0, effect_groups = 0, effects_lost = 0;
    uint64_t effects = 0, shadows = 0, stencil_clears = 0, passes = 0;
    uint64_t skinned = 0, skinned_tinted = 0, skinned_sphere = 0, skinned_odd = 0, runs_culled = 0, skinned_culled = 0, meshes_culled = 0;
    uint64_t let_go[4] = {0, 0, 0, 0}, let_go_longest = 0; // meshes, merged lists, creatures' parts, textures; us
    uint64_t ended_early = 0, kept_open = 0; // (frame_whole; those left to their vblank, their buffer on the screen)
    uint64_t worlds_begun = 0, worlds_again = 0; // the frames' worlds drawn apart, and those taken up again after a scene in their middle
    uint64_t us_ahead[4] = {}, us_ahead_most[4] = {}, ahead_blocks[4] = {}, ahead_bytes[4] = {}; // (KF4_AHEAD_LOG: meshes, their textures, lists, skinned)
    uint64_t lists_ahead = 0, lists_ready = 0; // (merged before they were drawn; made with their merged one there)
    uint64_t lists_merged = 0, merged_bytes = 0, merged_runs = 0, merged_blocks = 0;
    uint64_t setups_kept = 0, setups_made = 0, lists_kept = 0, lists_made = 0, lists_culled = 0;
    uint64_t us_native = 0, us_prims = 0, us_scene = 0, us_uploads = 0, us_setup = 0;
    uint64_t between_drawn = 0, between_shown = 0, between_bad = 0, between_cuts = 0, between_words = 0, us_between = 0, between_arm = 0, between_water = 0;
    uint64_t between_slow = 0, between_slow_windows = 0, between_rests = 0;
    uint64_t blended_runs[5] = {}, blended_tris[5] = {};
    uint64_t us_hashed = 0, bytes_hashed = 0, uploads_hashed = 0, us_copied = 0, bytes_copied = 0;
    uint64_t lines_from_draws = 0;
    uint64_t us_begin_call[2] = {}, us_end_call[2] = {}, between_arena_waits = 0, us_arena_waits = 0;
    uint64_t us_gpu_idle = 0, us_gpu_idle2 = 0, between_behind = 0, between_hurried = 0, between_rested = 0, solid_runs = 0;
    uint64_t shown_early = 0; // (show_swapped)
    uint64_t us_gpu_frame_left = 0, us_gpu_between = 0, between_spare_busy = 0, between_lent = 0;
    uint64_t between_widened = 0, between_spares = 0, between_waits = 0, us_between_waits = 0, between_late = 0;
    std::map<uint32_t, uint64_t> programs_left, targets_left;
};

class Renderer;
Renderer *renderer_for_handler;

class Renderer final : public GifEvents {
public:
    Renderer() : front_(*this), store_(limits()) { front_.set_poll(port_dmac_gif_poll); }

    static TextureStoreLimits limits() {
        TextureStoreLimits l;
        l.decoded_bytes = size_t(8) << 20;
        l.unowned_chunk_bytes = size_t(8) << 20; // (mostly the known uploads' own copies, shared)
        l.answers_kept = 2048;
        return l;
    }

    // What holds memory, to the log (KF4_VITA_GS_MEMORY=N: every N scenes; and when an allocation fails)
    void print_memory(const char *when) {
        TextureStoreCounts t = store_.counts();
        struct mallinfo m = mallinfo();
        fprintf(stderr,
                "[vita gs] memory %s (scene %llu): C heap %u KB used, %u KB taken; texture store %llu chunks %.1f MB, "
                "decoded %.1f MB; kept on the chip: meshes %.1f MB, textures %.1f MB\n",
                when, (unsigned long long)counts_.scenes, unsigned(m.uordblks >> 10), unsigned(m.arena >> 10),
                (unsigned long long)t.chunks_kept, double(t.chunk_bytes_kept) / 1048576.0,
                double(t.decoded_bytes_kept) / 1048576.0, double(meshes_arena_.used + meshes_more_.used) / 1048576.0,
                double(textures_arena_.used) / 1048576.0);
        size_t waiting = owners_.bytes_held(), runs = 0;
        for (const auto &g : meshes_) {
            runs += g.second.runs.capacity() * sizeof(Run) + sizeof(GpuMesh);
        }
        fprintf(stderr,
                "[vita gs] memory %s: the game's meshes %llu, %.1f MB; the renderer's %u, %.1f MB; uploads %u with %.1f "
                "MB waiting, %.1f MB of recent ones; bound %u, by content %u, palettes %u, texels %u, rects %u\n",
                when, (unsigned long long)rd_stats.meshes_held, double(rd_stats.mesh_bytes) / 1048576.0,
                unsigned(meshes_.size()), double(runs) / 1048576.0, unsigned(owners_.uploads_held()), double(waiting) / 1048576.0,
                double(recent_bytes_) / 1048576.0, unsigned(bound_.size()), unsigned(by_content_.size()),
                unsigned(palettes_.size()), unsigned(texels_.size()), unsigned(owners_.rects()));
        pcr_known_uploads_print(stderr);
    }

    bool open() {
        std::set_new_handler([] {
            if (renderer_for_handler) {
                renderer_for_handler->print_memory("when an allocation failed");
            }
            fprintf(stderr, "[fatal] out of memory\n"); // (tools/vita_run.sh ends its wait at this line)
            fflush(stderr);
            abort();
        });
        renderer_for_handler = this;
        flow.start();
        SceGxmInitializeParams init;
        memset(&init, 0, sizeof(init));
        // (with pictures between there are two buffers queued for each of the game's frames)
        init.displayQueueMaxPendingCount = between_ready() ? 3 : 2;
        init.displayQueueCallback = display_callback;
        init.displayQueueCallbackDataSize = sizeof(DisplayData);
        init.parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE;
        int err = sceGxmInitialize(&init);
        if (err < 0) {
            fprintf(stderr, "[vita gs] sceGxmInitialize: 0x%08x\n", unsigned(err));
            return false;
        }
        const uint32_t rw = SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE;
        const uint32_t vdm_bytes = 512u << 10, vertex_bytes = 4u << 20, fragment_bytes = 1u << 20, usse_bytes = 64u << 10;
        SceGxmContextParams cp;
        memset(&cp, 0, sizeof(cp));
        cp.hostMem = malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE);
        cp.hostMemSize = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
        cp.vdmRingBufferMem = gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, vdm_bytes, SCE_GXM_MEMORY_ATTRIB_READ);
        cp.vdmRingBufferMemSize = vdm_bytes;
        cp.vertexRingBufferMem = gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, vertex_bytes, SCE_GXM_MEMORY_ATTRIB_READ);
        cp.vertexRingBufferMemSize = vertex_bytes;
        cp.fragmentRingBufferMem =
            gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, fragment_bytes, SCE_GXM_MEMORY_ATTRIB_READ);
        cp.fragmentRingBufferMemSize = fragment_bytes;
        cp.fragmentUsseRingBufferMem = usse_block(usse_bytes, false, &cp.fragmentUsseRingBufferOffset);
        cp.fragmentUsseRingBufferMemSize = usse_bytes;
        if (!cp.vdmRingBufferMem || !cp.vertexRingBufferMem || !cp.fragmentRingBufferMem || !cp.fragmentUsseRingBufferMem) {
            return false;
        }
        if ((err = sceGxmCreateContext(&cp, &context_)) < 0) {
            fprintf(stderr, "[vita gs] sceGxmCreateContext: 0x%08x\n", unsigned(err));
            return false;
        }
        SceGxmRenderTargetParams tp;
        memset(&tp, 0, sizeof(tp));
        tp.width = SCREEN_W;
        tp.height = SCREEN_H;
        // (how many scenes of the screens' size the chip may have in hand at once: with pictures between, a frame's
        // and its picture's; KF4_VITA_SCENES=N)
        tp.scenesPerFrame = uint16_t(getenv("KF4_VITA_SCENES") ? atoi(getenv("KF4_VITA_SCENES")) : between_ready() ? 8 : 2);
        // (4x multisampling unless KF4_VITA_MSAA says otherwise: 0 or 1 none, 2 2x; docs/port/VITA.md, "4x MSAA")
        msaa_ = SCE_GXM_MULTISAMPLE_4X;
        if (const char *ms = getenv("KF4_VITA_MSAA")) {
            msaa_ = atoi(ms) >= 4 ? SCE_GXM_MULTISAMPLE_4X : atoi(ms) >= 2 ? SCE_GXM_MULTISAMPLE_2X : SCE_GXM_MULTISAMPLE_NONE;
        }
        tp.multisampleMode = msaa_;
        tp.driverMemBlock = -1;
        if ((err = sceGxmCreateRenderTarget(&tp, &target_)) < 0) {
            fprintf(stderr, "[vita gs] sceGxmCreateRenderTarget: 0x%08x\n", unsigned(err));
            return false;
        }
        targets_[0] = target_;
        // (the smaller sizes', for dynamic resolution: the same buffers and depth, drawn into their top left)
        sizes_ = 1;
        for (int i = 1; i < NSIZES; i++) {
            tp.width = SIZES[i].w;
            tp.height = SIZES[i].h;
            if ((err = sceGxmCreateRenderTarget(&tp, &targets_[i])) < 0) {
                fprintf(stderr, "[vita gs] sceGxmCreateRenderTarget (%ux%u): 0x%08x; the whole size only\n", SIZES[i].w,
                        SIZES[i].h, unsigned(err));
                break;
            }
            sizes_ = i + 1;
        }
        if (msaa_ != SCE_GXM_MULTISAMPLE_NONE && !(getenv("KF4_VITA_REST_MSAA") && atoi(getenv("KF4_VITA_REST_MSAA")) != 0)) {
            tp.width = SCREEN_W;
            tp.height = SCREEN_H;
            tp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
            if ((err = sceGxmCreateRenderTarget(&tp, &rest_target_)) < 0) {
                fprintf(stderr, "[vita gs] sceGxmCreateRenderTarget (the rest, no multisampling): 0x%08x\n", unsigned(err));
                rest_target_ = nullptr;
            }
            tp.multisampleMode = msaa_;
        }
        for (int i = 0; i < SCREENS; i++) {
            Screen &s = screens_[i];
            if (!make_screen_pixels(s)) {
                return false;
            }
            checked(sceGxmSyncObjectCreate(&s.sync), "sceGxmSyncObjectCreate");
            s.phys = i;
        }
        // (one depth buffer for every frame, as the GS's: kept from scene to scene; and a stencil, which stands for
        // the top bit of the frame's alpha where the game tests it: make_setup's DATE)
        // (multisampled: 2 by 2 samples a pixel at 4x, 2 by 1 at 2x)
        const uint32_t sx = msaa_ != SCE_GXM_MULTISAMPLE_NONE ? 2 : 1, sy = msaa_ == SCE_GXM_MULTISAMPLE_4X ? 2 : 1;
        const uint32_t samples = sx * SCREEN_W * sy * SCREEN_H;
        // (in video memory: it is loaded and stored whole at each scene, and the main memory's is slower for that,
        // 8 to 12% of a vblank with 4x multisampling; KF4_VITA_DEPTH_CDRAM=0 puts it there, as it falls back to)
        const bool cdram = !getenv("KF4_VITA_DEPTH_CDRAM") || atoi(getenv("KF4_VITA_DEPTH_CDRAM")) != 0;
        void *depth = cdram ? gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 4 * samples, rw) : nullptr;
        void *stencil = cdram && depth ? gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, samples, rw) : nullptr;
        if (!depth || !stencil) {
            depth = depth ? depth : gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 4 * samples, rw);
            stencil = gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, samples, rw);
        }
        if (!depth || !stencil) {
            return false;
        }
        memset(stencil, 0, samples);
        checked(sceGxmDepthStencilSurfaceInit(&depth_, SCE_GXM_DEPTH_STENCIL_FORMAT_DF32_S8,
                                              SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, sx * SCREEN_W, depth, stencil),
                "sceGxmDepthStencilSurfaceInit");
        sceGxmDepthStencilSurfaceSetForceLoadMode(&depth_, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED);
        sceGxmDepthStencilSurfaceSetForceStoreMode(&depth_, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
        // (KF4_VITA_DEPTH_NEAR=1, a test: the nearest and not the farthest where a frame's first scene has not cleared it,
        // so that what leans on it is not drawn)
        const bool nearest = getenv("KF4_VITA_DEPTH_NEAR") && atoi(getenv("KF4_VITA_DEPTH_NEAR")) != 0;
        sceGxmDepthStencilSurfaceSetBackgroundDepth(&depth_, nearest ? 1.0f : 0.0f);
        sceGxmDepthStencilSurfaceSetBackgroundStencil(&depth_, nearest ? 0xFF : 0);
        if (between_ready()) {
            // (the pictures between have a depth buffer of their own, which starts each one at the farthest and is
            // not kept after it: the frames' is as the game's frames left it, and the chip neither reads the one
            // nor writes the other for a picture, 2 MB each way)
            // (never loaded or stored, so any memory does: the main memory's contiguous part, which only a replacement
            // movie's player uses else, when the main memory's own is short with 4x multisampling, 10 MB of it)
            void *depth2 = gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, 4 * samples, rw);
            void *stencil2 = depth2 ? gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, samples, rw) : nullptr;
            if (!depth2 || !stencil2) {
                depth2 = depth2 ? depth2 : gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 4 * samples, rw);
                stencil2 = gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, samples, rw);
            }
            if (!depth2 || !stencil2) {
                return false;
            }
            checked(sceGxmDepthStencilSurfaceInit(&between_depth_, SCE_GXM_DEPTH_STENCIL_FORMAT_DF32_S8,
                                                  SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, sx * SCREEN_W, depth2, stencil2),
                    "sceGxmDepthStencilSurfaceInit");
            sceGxmDepthStencilSurfaceSetForceLoadMode(&between_depth_, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
            sceGxmDepthStencilSurfaceSetForceStoreMode(&between_depth_, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED);
            sceGxmDepthStencilSurfaceSetBackgroundDepth(&between_depth_, 0.0f);
            sceGxmDepthStencilSurfaceSetBackgroundStencil(&between_depth_, 0);
        }

        const uint32_t patch_bytes = 256u << 10;
        SceGxmShaderPatcherParams pp;
        memset(&pp, 0, sizeof(pp));
        pp.hostAllocCallback = patcher_alloc;
        pp.hostFreeCallback = patcher_free;
        pp.bufferMem = gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, patch_bytes, rw);
        pp.bufferMemSize = patch_bytes;
        pp.vertexUsseMem = usse_block(patch_bytes, true, &pp.vertexUsseOffset);
        pp.vertexUsseMemSize = patch_bytes;
        pp.fragmentUsseMem = usse_block(patch_bytes, false, &pp.fragmentUsseOffset);
        pp.fragmentUsseMemSize = patch_bytes;
        if (!pp.bufferMem || !pp.vertexUsseMem || !pp.fragmentUsseMem ||
            (err = sceGxmShaderPatcherCreate(&pp, &patcher_)) < 0) {
            fprintf(stderr, "[vita gs] sceGxmShaderPatcherCreate: 0x%08x\n", unsigned(err));
            return false;
        }
        meshes_arena_.open(static_cast<uint8_t *>(
            gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, MESH_BYTES, SCE_GXM_MEMORY_ATTRIB_READ)), MESH_BYTES);
        // (what does not fit there; in main memory, the video memory being given out: the frame whose meshes filled it
        // had everything let go and made again, 300 ms)
        meshes_more_.open(static_cast<uint8_t *>(
            gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, MESH_MORE_BYTES, SCE_GXM_MEMORY_ATTRIB_READ)), MESH_MORE_BYTES);
        textures_arena_.open(static_cast<uint8_t *>(
            gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, TEXTURE_BYTES, SCE_GXM_MEMORY_ATTRIB_READ)), TEXTURE_BYTES);
        if (!meshes_arena_.base || !textures_arena_.base) {
            return false;
        }
        // (the pictures uploaded into a frame, frame_upload: without it they go the textures' way)
        pictures_.base = static_cast<uint8_t *>(
            gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, PICTURE_BYTES, SCE_GXM_MEMORY_ATTRIB_READ));
        pictures_.size = pictures_.base ? PICTURE_BYTES : 0;
        hold_.base = static_cast<uint8_t *>(malloc(PRIM_BYTES));
        hold_.size = hold_.base ? PRIM_BYTES : 0;
        notify_ = sceGxmGetNotificationRegion();
        vis_base_ = static_cast<uint32_t *>(gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, (SCREENS + 1) * VIS_BYTES,
                                                      SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE));
        if (vis_base_) {
            memset(vis_base_, 0, (SCREENS + 1) * VIS_BYTES);
        }
        between_on_ = between_ready();
        prim_arenas_ = between_on_ ? PRIM_ARENAS : 3;
        notify_[BETWEEN_NOTIFY] = 0;
        if (flow.events) {
            for (int i = FLOW_NOTIFY; i < FLOW_SCENES; i++) {
                notify_[i] = 0;
            }
            const SceUID thread = sceKernelCreateThread("kf4-flow", flow_thread, 0x40, 0x2000, 0, SCE_KERNEL_CPU_MASK_USER_2, nullptr);
            if (thread >= 0) {
                sceKernelStartThread(thread, sizeof(notify_), &notify_);
            }
        }
        for (int i = 0; i < prim_arenas_; i++) {
            prims_[i].base = static_cast<uint8_t *>(
                gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, PRIM_BYTES, SCE_GXM_MEMORY_ATTRIB_READ));
            prims_[i].size = PRIM_BYTES;
            if (!prims_[i].base) {
                return false;
            }
            notify_[i] = 0;
        }
        // (the triangles of a batch of primitives, in order: 0 1 2, 3 4 5 ...)
        prim_indices_ = static_cast<uint16_t *>(
            gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 2 * 32768, SCE_GXM_MEMORY_ATTRIB_READ));
        if (!prim_indices_) {
            return false;
        }
        for (uint32_t i = 0; i < 32768; i++) {
            prim_indices_[i] = uint16_t(i);
        }
        hud_switch(port_extra(PORT_EXTRA_PERFORMANCE) != 0);
        if (!make_vertex_programs()) {
            return false;
        }
        // (the first pixel shaders: the flat fill and the plain textured ones, before the first frame needs them)
        fragment_program(0, SCE_GXM_COLOR_MASK_ALL, 0, ms_for(0));
        front_.use_known_blocks(&process_known_blocks());
        // the screen: black until the game shows a frame
        DisplayData shown = {screens_[0].pixels, nullptr, 0, -1, 0, 0, 0, 2, now_us()};
        display_callback(&shown);
        shown_ = 0;
        on_display_phys_ = 0;
        on_screen[0].store(1);
        if (between_on_) {
            if (!make_screen_pixels(spare_) || !make_screen_pixels(between_[0]) || !make_screen_pixels(between_[1])) {
                return false;
            }
            // (dynamic resolution's worlds drawn smaller: none, and the world is always drawn whole, if the video memory
            // is short)
            static const bool dynres_on = !getenv("KF4_VITA_DYNRES") || atoi(getenv("KF4_VITA_DYNRES")) != 0;
            if (dynres_on && !whole_size() && (!make_screen_pixels(world_[0]) || !make_screen_pixels(world_[1]))) {
                fprintf(stderr, "[vita gs] no video memory for dynamic resolution's worlds: the whole size only\n");
                world_[0].pixels = world_[1].pixels = nullptr; // (a block made is kept: 2 MB)
            }
            spare_.phys = PHYS_SPARE;
            between_[0].phys = PHYS_BETWEEN;
            between_[1].phys = PHYS_BETWEEN + 1;
            checked(sceGxmSyncObjectCreate(&flip_sync_[0]), "sceGxmSyncObjectCreate");
            checked(sceGxmSyncObjectCreate(&flip_sync_[1]), "sceGxmSyncObjectCreate");
        }
        if (getenv("KF4_VITA_SHOTS")) {
            const SceUID thread = sceKernelCreateThread("kf4-shots", shots_thread, 64, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, nullptr);
            if (thread >= 0) {
                sceKernelStartThread(thread, 0, nullptr);
            }
        }
        if (getenv("KF4_VITA_WATCH")) {
            const SceUID thread = sceKernelCreateThread("kf4-watch", watch_thread, 64, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, nullptr);
            if (thread >= 0) {
                sceKernelStartThread(thread, 0, nullptr);
            }
        }
        if (getenv("KF4_VITA_TEAR")) {
            const SceUID thread = sceKernelCreateThread("kf4-tear", tear_thread, 64, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, nullptr);
            tear_on_ = thread >= 0 && sceKernelStartThread(thread, 0, nullptr) >= 0;
        }
        if (getenv("KF4_VITA_CHIP_CHECK")) {
            chip_check(atoi(getenv("KF4_VITA_CHIP_CHECK")));
        }
        // (--widescreen, or the settings': the game draws its frame for a 16:9 picture, port/platform/gs.c, and the
        // screen, 960 by 544, is that but for 4 pixels across)
        set_view();
        fprintf(stderr, "[vita gs] the Vita's renderer is up: %ux%u, the game's frame %.0f pixels across (%.2f s)\n", SCREEN_W,
                SCREEN_H, view_w_, port_wall_seconds());
        return true;
    }

    // KF4_VITA_CHIP_CHECK=MS, a check before a measurement: is the chip ours alone? Scenes of nothing, 32 pixels square, one
    // after another for so long: each takes half a millisecond, and one that takes longer waited for somebody else's. After
    // a restart the system's shell, never unlocked, drew behind the app for 5 ms at every vblank, a third of the chip, and
    // half a night's timings were wrong by it (2026-12-24).
    void chip_check(int ms) {
        SceGxmRenderTargetParams tp;
        memset(&tp, 0, sizeof(tp));
        tp.width = tp.height = 32;
        tp.scenesPerFrame = 1;
        tp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
        tp.driverMemBlock = -1;
        SceGxmRenderTarget *target = nullptr;
        SceGxmColorSurface surface;
        // (into the first bytes of the first screen, which is black and made black again)
        if (sceGxmCreateRenderTarget(&tp, &target) < 0 ||
            sceGxmColorSurfaceInit(&surface, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                   SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, 32, 32, SCREEN_STRIDE, screens_[0].pixels) < 0) {
            return;
        }
        const uint64_t from = now_us();
        uint64_t taken = 0, scenes = 0, waited = 0;
        unsigned int serial = notify_[BETWEEN_NOTIFY];
        while (now_us() - from < uint64_t(ms) * 1000) {
            const uint64_t at = now_us();
            if (sceGxmBeginScene(context_, 0, target, nullptr, nullptr, nullptr, &surface, nullptr) < 0) {
                break;
            }
            SceGxmNotification n = {&notify_[BETWEEN_NOTIFY], ++serial};
            sceGxmEndScene(context_, nullptr, &n);
            while (notify_[BETWEEN_NOTIFY] != serial && now_us() - at < 100000) {
                sceKernelDelayThread(50);
            }
            const uint64_t us = now_us() - at;
            scenes++;
            if (us > 1500) {
                waited++;
                taken += us - 500;
            }
        }
        const uint64_t all = std::max<uint64_t>(now_us() - from, 1);
        notify_[BETWEEN_NOTIFY] = 0;
        sceGxmFinish(context_);
        sceGxmDestroyRenderTarget(target);
        fprintf(stderr, "[vita gs] the chip checked for %u ms: something else had it for %u%% of them (%u times, %.1f ms each; %u scenes)%s\n",
                unsigned(all / 1000), unsigned(taken * 100 / all), unsigned(waited), waited ? double(taken) / 1000.0 / double(waited) : 0.0,
                unsigned(scenes), taken * 100 / all > 5 ? ": TIMINGS WILL BE WRONG" : "");
    }

    // The game's frame across the screen: all of it, or its 4:3 middle with bars beside it
    void set_view() {
        view_w_ = port_widescreen() ? float(SCREEN_W) : VIEW_W;
        auto view = [this](Screen &sc) {
            sc.vw = view_w_ * float(SIZES[sc.size].w) / float(SCREEN_W);
            sc.vx = (float(SIZES[sc.size].w) - sc.vw) / 2.0f;
        };
        for (Screen &sc : screens_) {
            view(sc);
        }
        view(spare_);
        view(between_[0]);
        view(between_[1]);
        view(world_[0]);
        view(world_[1]);
        surface_bound_.clear(); // (each says where in its buffer the frame is)
    }

    void close() {
        if (!context_) {
            return;
        }
        if (open_ >= 0) {
            end_scene();
        }
        sceGxmFinish(context_);
        sceGxmDisplayQueueFinish();
    }

    void feed(int path, const void *data, size_t bytes) {
        Stage stage(ST_READER);
        uint64_t t0 = times_every_ ? now_us() : 0;
        memset(feed_parts_, 0, sizeof(feed_parts_));
        front_.feed(path, std::span<const uint8_t>(static_cast<const uint8_t *>(data), bytes));
        if (times_every_) {
            uint64_t took = now_us() - t0;
            feed_us_[path & 3] += took;
            feed_calls_[path & 3]++;
            feed_bytes_[path & 3] += bytes;
            if (feed_printed_) {
                feed_printed_ = false; // (the print's own time)
            } else if (took > feed_longest_) {
                feed_longest_ = took;
                feed_longest_bytes_ = bytes;
                feed_longest_path_ = path;
                memcpy(feed_longest_copy_, data, std::min<size_t>(bytes, sizeof(feed_longest_copy_)));
                memcpy(feed_longest_parts_, feed_parts_, sizeof(feed_parts_));
            }
        }
    }

    // All the data left of the path's IMAGE tag, as a known block's name (vita_gs_gif_image_known)
    void image_known(int path, const uint64_t *values, size_t count, uint32_t qwords) {
        Stage stage(ST_READER);
        memset(feed_parts_, 0, sizeof(feed_parts_));
        front_.feed_image_known(path, std::span<const uint64_t>(values, count), qwords);
    }

    // A register packet whole (vita_gs_registers)
    void registers(const uint64_t *packet, size_t count) {
        if (times_every_) { // (the packets' times and the longest of them: feed's)
            feed(1, packet, (count + 1) * 16);
            return;
        }
        Stage stage(ST_READER);
        front_.feed_registers(1, packet, count);
    }

    void read_fifo(void *dst, uint32_t qwords) {
        size_t want = size_t(qwords) * 16, have = std::min(want, fifo_.size() - std::min(fifo_at_, fifo_.size()));
        memset(dst, 0, want);
        if (have) {
            memcpy(dst, fifo_.data() + fifo_at_, have);
            fifo_at_ += have;
        }
    }

    // (the DMA controller's thread, with no work) some of what is to be made ready
    bool ahead_idle() { return ahead_some(); }

    // (the DMA controller's thread, with no work) while a load stops the game's vblanks, the loading screen drawn
    // each 60th of a second all the same
    void idle() {
        if (port_loading_brightness() < 0) {
            return;
        }
        const uint64_t now = now_us();
        if (now - last_vsync_us_ < 50000 || now - last_loading_us_ < 16000) {
            return;
        }
        last_loading_us_ = now;
        loading_vblank();
    }

    void vsync(const uint64_t *privileged) {
        Stage stage(ST_VSYNC);
        vsync_began_us_ = now_us();
        ahead_starved_ += !ahead_.empty();
        uint64_t pmode = privileged[0];
        vblanks_++;
        flow.vblank.store(uint32_t(vblanks_), std::memory_order_relaxed);
        flow.note("vsync");
        if (dialog_wanted.load(std::memory_order_acquire) || dialog_open_) {
            if (dialog_vblank()) {
                return;
            }
        }
        if ((port_extra(PORT_EXTRA_PERFORMANCE) != 0) != hud_) {
            hud_switch(!hud_); // (the System menu's Extras page: port/include/port/extras.h)
        }
        if ((port_widescreen() != 0) != (view_w_ >= float(SCREEN_W))) { // (the title's Settings: port/include/port/console.h)
            flush_prims();
            if (open_ >= 0) {
                end_scene();
            }
            set_view();
        }
        shots_vblank.store(vblanks_, std::memory_order_relaxed);
        if (log_targets_) {
            uint64_t d1 = privileged[0x70 / 8], d2 = privileged[0x90 / 8];
            note_once(mix(mix(pmode, d1), d2), "shown: PMODE 0x%llx, DISPFB1 FBP %u FBW %u PSM 0x%x, DISPFB2 FBP %u FBW %u PSM 0x%x, "
                      "SMODE2 0x%llx", (unsigned long long)pmode, bits(d1, 0, 9), bits(d1, 9, 6), bits(d1, 15, 5), bits(d2, 0, 9),
                      bits(d2, 9, 6), bits(d2, 15, 5), (unsigned long long)privileged[0x20 / 8]);
        }
        // How the last quick save or load went (the Vita's own request: port/sdk/libpad.c): the bars beside the
        // picture in a colour for two thirds of a second, fading; there is no text to say it in
        {
            int kind = 0;
            unsigned int count = port_quick_outcome(&kind);
            if (count != outcomes_) {
                outcomes_ = count;
                notice_kind_ = kind;
                notice_left_ = NOTICE_VBLANKS;
            }
            static const uint8_t colours[4][3] = {{0, 0, 0}, {0, 150, 40}, {20, 70, 190}, {170, 20, 20}};
            const uint8_t *c = colours[notice_left_ > 0 && notice_kind_ >= 1 && notice_kind_ <= 3 ? notice_kind_ : 0];
            for (int i = 0; i < 3; i++) {
                bar_colour_[i] = uint8_t(c[i] * std::max(notice_left_, 0) / NOTICE_VBLANKS);
            }
            notice_left_ -= notice_left_ > 0;
        }
        edges_ = port_picture_edges();
        if (!(pmode & 3)) {
            return; // (neither circuit on: the screen stays as it is)
        }
        uint32_t fbp = uint32_t(((pmode & 2) ? privileged[0x90 / 8] : privileged[0x70 / 8]) & 0x1FF);
        // (interlaced with every line read each field, as the menus are: the frame is 224 lines, each shown as two.
        // Taken when it changes: the draws say it sooner, frame_lines_of)
        const uint32_t smode2 = uint32_t(privileged[0x20 / 8] & 3);
        if (smode2 != smode2_seen_) {
            smode2_seen_ = smode2;
            lines_ = smode2 == 3 ? GS_H / 2.0f : GS_H;
        }
        // (KF4_VITA_GS_PACE=N: the time a vblank takes, every N vblanks)
        static const uint64_t pace = getenv("KF4_VITA_GS_PACE") ? strtoull(getenv("KF4_VITA_GS_PACE"), nullptr, 0) : 0;
        if (pace && ++pace_vblanks_ % pace == 0) {
            uint64_t now = now_us();
            fprintf(stderr, "[vita gs] vblank %llu: %.2f ms a vblank over the last %llu, %llu scenes and %llu frames shown so far "
                            "(%llu of them drawn into the buffer on the screen)\n",
                    (unsigned long long)pace_vblanks_, double(now - pace_at_) / 1000.0 / double(pace), (unsigned long long)pace,
                    (unsigned long long)counts_.scenes, (unsigned long long)counts_.shown, (unsigned long long)counts_.redrawn);
            pace_at_ = now;
            if (tear_on_) {
                const uint32_t v = tear_watch.vblanks.exchange(0), t = tear_watch.torn.exchange(0), n = tear_watch.reads.exchange(0);
                fprintf(stderr, "[vita gs] vblank %llu: the buffer on the screen drawn into in %u of %u of the screen's vblanks (%u "
                                "looks), queued %.1f ms after one; frames shown for 1, 2, 3, 4 or more vblanks: %u %u %u %u; by place",
                        (unsigned long long)pace_vblanks_, t, v, n,
                        tear_flips_ ? double(tear_flip_sum_) / 1000.0 / double(tear_flips_) : 0.0,
                        tear_watch.held[0].exchange(0) + tear_watch.held[1].exchange(0), tear_watch.held[2].exchange(0),
                        tear_watch.held[3].exchange(0), tear_watch.held[4].exchange(0));
                tear_flip_sum_ = tear_flips_ = 0;
                for (auto &row : tear_watch.by_place) {
                    fprintf(stderr, " %u %u %u %u;", row[0], row[1], row[2], row[3]);
                    memset(row, 0, sizeof(row));
                }
                fprintf(stderr, "\n");
            }
        }
        int slot = screen_of(fbp, true);
        uint64_t t0 = now_us();
        pace_waited_ = waited_all_; // (this vblank's own waits are in the DMA thread's time only once it is over)
        flush_prims();
        if (open_ != slot && has_held(slot)) { // (a frame of nothing but kept batches)
            if (open_ >= 0) {
                end_scene();
            }
            begin_scene(slot);
        }
        if (hud_ && (open_ == slot || slot != shown_)) {
            hud_frames_++; // (the game drew into the buffer on the screen, or put the other one there)
        }
        movie_over(slot); // (a replacement movie's picture: port/platform/vita_movie.c)
        if (split_open_ && split_slot_ == slot) {
            finish_split(); // (shown with no mark at the world's end)
        }
        if (open_ == slot) {
            end_scene();
        }
        if (hud_) {
            hud_sample();
        }
        // (with pictures between, a frame drawn into the buffer on the screen can go into the spare, begin_scene, and
        // the screen then shows other memory: such a frame is shown as a change of buffer would show it. A game that
        // draws into the one buffer it shows, as the movies do, showed nothing new otherwise: the opening was black)
        const bool redrawn = between_on_ && slot == shown_ && slot >= 0 && slot < SCREENS && screens_[slot].drawn &&
                             screens_[slot].phys != on_display_phys_;
        counts_.redrawn += redrawn;
        const bool flipped = slot != shown_ || redrawn;
        if (flipped) {
            if (tear_on_) {
                const uint32_t since = sceKernelGetProcessTimeLow() - tear_watch.vblank_us.load();
                tear_flip_sum_ += std::min(since, 20000u);
                tear_flips_++;
            }
            show(screens_[slot]);
            shown_ = slot;
            counts_.shown++;
        }
        if (between_on_) {
            // (let go a little before the pictures are tried again: what is queued has then been shown)
            // (nor is there any while no camera moves, or at Frame Rate 30: between_still_)
            flips_held.store(vblanks_ + 8 < std::max(slow_until_, between_off_until_) || held_still(), std::memory_order_relaxed);
            between_vsync(slot, flipped);
        }
        record_vblank(flipped || rec_early_); // (shown before its vblank, show_swapped: a frame shown as well)
        rec_early_ = false;
        water_unseen_now.store(water_unseen(), std::memory_order_relaxed); // (for the game: vita_gs_water_unseen)
        screens_[slot].drawn = false;
        screens_[slot].used = ++clock_;
        for (int i = SCREENS; i < SURFACES; i++) {
            screens_[i].depth_kept = false;
        }
        if ((++list_sweeps_ & 255) == 0) {
            // (a kept list holds its meshes: one not asked for in a while lets them go)
            for (DrawList &l : lists_) {
                if (l.valid && uint32_t(counts_.scenes) - l.used > 300) {
                    l = DrawList();
                }
            }
        }
        // (a map's places go as its blocks do, while the next one's textures are being made; else only when there are
        // far more than a map has)
        owners_.tidy(blocks_forgotten_ ? 512 : 2048);
        blocks_forgotten_ = false;
        if (bound_.size() > 4096 || by_content_.size() > 8192) { // (the old ones are not asked for again)
            state_changed();
            bound_.clear();
            bound_recent_.forget();
            bound_serial_++;
            by_content_.clear();
        }
        // (the menus draw a field while the other is shown, so a scene is open at every vblank: after three the
        // scene is ended for it, and what is kept for the others drawn)
        if (reset_wanted_ && ++reset_waits_ > 3) {
            flush_prims();
            if (open_ >= 0) {
                end_scene();
            }
            for (int tries = 0; !held_.empty() && tries < SURFACES; tries++) {
                begin_scene(held_.front().slot);
                end_scene();
            }
            counts_.resets_forced++;
        }
        if (reset_wanted_ && open_ < 0 && held_.empty()) {
            reset_waits_ = 0;
            // (the meshes' or textures' memory is full: all let go between two scenes, each kept again as it is next
            // drawn; no draw's state is held here)
            sceGxmFinish(context_);
            tape_forget(); // (its words name the meshes' and the textures' memory)
            meshes_.clear();
            meshes_recent_.forget();
            lists_forget();
            merged_.clear();
            skin_lists_.assign(LISTS, SkinList());
            menu_meshes_.clear();
            texels_.clear();
            palettes_.clear();
            bound_.clear();
            bound_recent_.forget();
            bound_serial_++;
            by_content_.clear();
            fprintf(stderr, "[vita gs] vblank %llu: the models' memory (%u KB used) or the textures' (%u KB) or the heap full: all let go\n",
                    (unsigned long long)vblanks_, unsigned((meshes_arena_.used + meshes_more_.used) >> 10),
                    unsigned(textures_arena_.used >> 10));
            meshes_arena_.empty();
            meshes_more_.empty();
            textures_arena_.empty();
            later_.clear();
            going_step_ = 0;
            prim_state_ = false;
            reset_wanted_ = false;
            counts_.resets++;
        }
        if (open_ < 0 && held_.empty() && !reset_wanted_) {
            let_go_some();
        }
        loading_vblank();
        last_vsync_us_ = now_us();
        counts_.us_scene += now_us() - t0;
    }

    void read_screen(uint32_t *rgba) {
        flush_prims();
        if (open_ >= 0) {
            end_scene();
        }
        sceGxmFinish(context_);
        // (KF4_VITA_BETWEEN_DUMP=1: the picture between when that is what is on the screen, at a frame's second vblank.
        // Without it --dump-frames gives the game's frames, as it does with no pictures between.)
        static const bool between = getenv("KF4_VITA_BETWEEN_DUMP") != nullptr;
        const Screen &on = between && on_display_phys_ == between_[0].phys   ? between_[0]
                           : between && on_display_phys_ == between_[1].phys ? between_[1]
                                                                             : screens_[shown_];
        if (on.size != 0) {
            upscale(on.pixels, on.size, rgba, SCREEN_W); // (drawn at a smaller size: as the display shows it)
        }
        for (uint32_t y = 0; on.size == 0 && y < SCREEN_H; y++) {
            memcpy(rgba + size_t(y) * SCREEN_W, on.pixels + size_t(y) * SCREEN_STRIDE * 4, SCREEN_W * 4);
        }
        // (KF4_VITA_GS_DUMP_BUFFERS=1: with a picture of the screen, the small buffers the game draws into, as raw
        // files of 4 bytes a pixel)
        static const bool buffers = getenv("KF4_VITA_GS_DUMP_BUFFERS") != nullptr;
        for (int i = SCREENS; buffers && i < SNAPSHOT; i++) {
            const Screen &sc = screens_[i];
            if (!small_target(i)) {
                continue;
            }
            char path[128];
            snprintf(path, sizeof(path), "ux0:data/holyland/buffer_%u_%ux%u_%llu.raw", sc.fbp, sc.w, sc.h,
                     (unsigned long long)vblanks_);
            if (FILE *f = fopen(path, "wb")) {
                fwrite(sc.pixels, 4, size_t(sc.w) * sc.h, f);
                fclose(f);
            }
        }
        for (size_t i = 0; i < size_t(SCREEN_W) * SCREEN_H; i++) {
            rgba[i] |= 0xFF000000u;
        }
    }

    void print_ahead(FILE *out) const {
        size_log.print(out);
        if (!getenv("KF4_AHEAD_LOG")) {
            return;
        }
        static const char *const what[4] = {"meshes", "meshes and their textures", "lists", "skinned meshes"};
        for (int i = 0; i < 4; i++) {
            fprintf(out, "[ahead] %s: %.1f ms for %llu blocks (the longest %.1f), %.0f KB of vertices\n", what[i],
                    double(counts_.us_ahead[i]) / 1000.0, (unsigned long long)counts_.ahead_blocks[i],
                    double(counts_.us_ahead_most[i]) / 1000.0, double(counts_.ahead_bytes[i]) / 1024.0);
        }
        fprintf(out, "[ahead] %llu worlds drawn apart, %llu times one taken up again\n", (unsigned long long)counts_.worlds_begun,
                (unsigned long long)counts_.worlds_again);
        fprintf(out, "[ahead] %llu scenes ended before their vblank, %llu left to it; %u lots still to make\n", (unsigned long long)counts_.ended_early, (unsigned long long)counts_.kept_open,
                unsigned(ahead_.size()));
    }

    void print(FILE *out) {
        const Counts &c = counts_;
        if (between_on_) {
            const double n = c.between_drawn ? double(c.between_drawn) : 1.0;
            fprintf(out,
                    "[stats] vita gs pictures between: %llu drawn (%.2f ms and %.0f KB of kept draws each), %llu shown; frames "
                    "without one for a camera that jumped %llu, for something that cannot be drawn again %llu; %llu meshes "
                    "drawn for the frame before's camera alone; %llu draws of the arm half way, %llu of the reflection's water moved\n",
                    (unsigned long long)c.between_drawn, double(c.us_between) / 1000.0 / n, double(c.between_words) * 4.0 / 1024.0 / n,
                    (unsigned long long)c.between_shown, (unsigned long long)c.between_cuts, (unsigned long long)c.between_bad,
                    (unsigned long long)c.between_widened, (unsigned long long)c.between_arm, (unsigned long long)c.between_water);
            fprintf(out,
                    "[stats] vita gs pictures between, the chip's time (KF4_VITA_GPU_TIME=1): %.2f ms for a picture between, "
                    "%.2f ms left of the frame's own scenes when it was whole; scenes begun in a buffer on the screen with the "
                    "spare there too: %llu\n",
                    double(c.us_gpu_between) / 1000.0 / n, double(c.us_gpu_frame_left) / 1000.0 / n,
                    (unsigned long long)c.between_spare_busy);
            fprintf(out, "[stats] vita gs (KF4_VITA_GPU_TIME=1) sceGxmFinish with nothing to wait for: %.2f ms; after the picture's scene was drawn: %.2f ms\n",
                    double(c.us_gpu_idle) / 1000.0 / n, double(c.us_gpu_idle2) / 1000.0 / n);
            fprintf(out,
                    "[stats] vita gs pictures between, the screen's turns: %llu frames begun in the spare buffer, %llu scenes' "
                    "ends waited for their buffer to leave the screen (%.2f ms each), %llu frames in a buffer for pictures between, %llu pictures not drawn with both their "
                    "buffers on the screen or queued, %llu with the screen two buffers behind (%llu rests of 240 vblanks after "
                    "four of those), %llu rests after 60 vblanks in which the game ran under its speed with them, %llu left out with the game late\n",
                    (unsigned long long)c.between_spares, (unsigned long long)c.between_waits,
                    double(c.us_between_waits) / 1000.0 / (c.between_waits ? double(c.between_waits) : 1.0),
                    (unsigned long long)c.between_lent, (unsigned long long)c.between_late, (unsigned long long)c.between_behind,
                    (unsigned long long)c.between_rests,
                    (unsigned long long)c.between_slow_windows, (unsigned long long)c.between_hurried);
        }
        if (c.scene_gpu_n) {
            fprintf(out, "[stats] vita gs (KF4_VITA_SCENE_TIME=1) the chip's time for a screen's scene: %.2f ms, of %llu\n",
                    double(c.us_scene_gpu) / 1000.0 / double(c.scene_gpu_n), (unsigned long long)c.scene_gpu_n);
        }
        if (c.world_gpu_n || c.rest_gpu_n) {
            fprintf(out, "[stats] vita gs (KF4_VITA_SCENE_TIME=1) of those, a world drawn smaller: %.2f ms, of %llu; the rest at the whole "
                         "size, over it scaled up: %.2f ms, of %llu\n",
                    double(c.us_world_gpu) / 1000.0 / double(std::max<uint64_t>(c.world_gpu_n, 1)), (unsigned long long)c.world_gpu_n,
                    double(c.us_rest_gpu) / 1000.0 / double(std::max<uint64_t>(c.rest_gpu_n, 1)), (unsigned long long)c.rest_gpu_n);
        }
        if (c.small_gpu_n) {
            fprintf(out, "[stats] vita gs (KF4_VITA_SCENE_TIME=1) the chip's time for a scene of the game's own buffers: %.2f ms, of %llu\n",
                    double(c.us_small_gpu) / 1000.0 / double(c.small_gpu_n), (unsigned long long)c.small_gpu_n);
        }
        fprintf(out,
                "[stats] vita gs: %llu scenes, %llu frames shown; native draws %llu in %llu runs (%llu triangles); "
                "primitives %llu in %llu batches\n",
                (unsigned long long)c.scenes, (unsigned long long)c.shown, (unsigned long long)c.draws,
                (unsigned long long)c.runs, (unsigned long long)c.triangles, (unsigned long long)c.prims,
                (unsigned long long)c.prim_batches);
        fprintf(out, "[stats] vita gs: %llu runs of the maps' meshes drawn with no blend, their alpha being 1 all over\n",
                (unsigned long long)c.solid_runs);
        fprintf(out, "[stats] vita gs, uploads of 16 KB and over named by their bytes: %llu, %.1f MB hashed in %.0f ms (%.0f MB a "
                     "second); %.1f MB of them copied to keep in %.0f ms\n",
                (unsigned long long)c.uploads_hashed, double(c.bytes_hashed) / 1048576.0, double(c.us_hashed) / 1000.0,
                c.us_hashed ? double(c.bytes_hashed) / 1048576.0 / (double(c.us_hashed) / 1e6) : 0.0,
                double(c.bytes_copied) / 1048576.0, double(c.us_copied) / 1000.0);
        fprintf(out, "[stats] vita gs, the maps' meshes' runs left blended (runs, triangles): another blend than source over %llu %llu, "
                     "a fixed alpha %llu %llu, the texture's alpha %llu %llu, a vertex's alpha under 0x80 %llu %llu, the alpha test "
                     "%llu %llu\n",
                (unsigned long long)c.blended_runs[0], (unsigned long long)c.blended_tris[0], (unsigned long long)c.blended_runs[1],
                (unsigned long long)c.blended_tris[1], (unsigned long long)c.blended_runs[2], (unsigned long long)c.blended_tris[2],
                (unsigned long long)c.blended_runs[3], (unsigned long long)c.blended_tris[3], (unsigned long long)c.blended_runs[4],
                (unsigned long long)c.blended_tris[4]);
        fprintf(out, "[stats] vita gs, dynamic resolution: pictures shown at %ux%u %llu, at %ux%u %llu, at %ux%u %llu; %llu steps down, "
                     "%llu up (sizes there are targets for: %d); %llu worlds drawn smaller scaled up into their frames; pictures the chip was late with %llu, %.0f in the last second\n",
                SIZES[0].w, SIZES[0].h, (unsigned long long)dynres_pictures[0].load(), SIZES[1].w, SIZES[1].h,
                (unsigned long long)dynres_pictures[1].load(), SIZES[2].w, SIZES[2].h, (unsigned long long)dynres_pictures[2].load(),
                (unsigned long long)dynres_steps_down.load(), (unsigned long long)dynres_steps_up.load(), sizes_,
                (unsigned long long)c.world_scaled, (unsigned long long)dynres_late_total.load(), double(dynres_busy_permille.load()));
        fprintf(out, "[stats] vita gs, the chip's calls for a scene, in all: %.0f ms beginning the screens' scenes and %.0f ms ending them; "
                     "%.0f ms and %.0f ms the other buffers'\n",
                double(c.us_begin_call[0]) / 1000.0, double(c.us_end_call[0]) / 1000.0, double(c.us_begin_call[1]) / 1000.0,
                double(c.us_end_call[1]) / 1000.0);
        fprintf(out, "[stats] vita gs, the primitives' memories: %.0f ms in all waiting for the scene that last read one, %llu waits for "
                     "a picture between that did\n",
                double(c.us_arena_waits) / 1000.0, (unsigned long long)c.between_arena_waits);
        fprintf(out,
                "[stats] vita gs kept: %llu meshes (%.1f MB, %llu refused), %llu textures (%.1f MB), %llu palettes, "
                "%llu times all let go (%llu of them with the open scene ended for it, %llu for the C heap); %u pixel programs\n",
                (unsigned long long)c.meshes, double(c.mesh_bytes) / 1048576.0, (unsigned long long)c.meshes_refused,
                (unsigned long long)c.textures, double(c.texture_bytes) / 1048576.0, (unsigned long long)c.palettes,
                (unsigned long long)c.resets, (unsigned long long)c.resets_forced, (unsigned long long)c.heap_resets,
                unsigned(fragment_programs_.size()));
        fprintf(out,
                "[stats] vita gs not drawn: %llu that read a frame as a texture, %llu with no texture to read, %llu that never pass, %llu into other targets, "
                "%llu native draws lost, %llu points and lines, %llu uploads into a frame that are not its own pictures, %llu with no pixel program; "
                "%llu alpha tests not made, %llu flat-shaded runs drawn smooth, %llu copies of a frame not made\n",
                (unsigned long long)c.frame_source, (unsigned long long)c.no_texture, (unsigned long long)c.never,
                (unsigned long long)c.other_target,
                (unsigned long long)c.lost, (unsigned long long)c.points_lines, (unsigned long long)(c.frame_uploads - c.frame_pictures),
                (unsigned long long)c.shader_misses, (unsigned long long)c.alpha_tests_other, (unsigned long long)c.flat,
                (unsigned long long)c.frame_copies_lost);
        fprintf(out, "[stats] vita gs out of view and not drawn: %llu whole meshes; of the others, %llu runs of the maps' "
                     "meshes, %llu of the skinned models'\n",
                (unsigned long long)c.meshes_culled, (unsigned long long)c.runs_culled, (unsigned long long)c.skinned_culled);
        fprintf(out, "[stats] vita gs runs' set-ups: %llu kept from the time before, %llu made; draws' lists of meshes: %llu "
                     "kept, %llu made, %llu out of view whole\n",
                (unsigned long long)c.setups_kept, (unsigned long long)c.setups_made, (unsigned long long)c.lists_kept,
                (unsigned long long)c.lists_made, (unsigned long long)c.lists_culled);
        fprintf(out, "[stats] vita gs lists of meshes merged: %llu (%.1f MB), their %llu blocks drawn in %llu draws; %llu merged ahead, %llu lists made with theirs there\n",
                (unsigned long long)c.lists_merged, double(c.merged_bytes) / 1048576.0, (unsigned long long)c.merged_blocks,
                (unsigned long long)c.merged_runs, (unsigned long long)c.lists_ahead, (unsigned long long)c.lists_ready);
        fprintf(out,
                "[stats] vita gs skinned models: %llu draws, %llu with a colour scale (drawn as 0), %llu shine passes, %llu vertices "
                "whose Q is not 1 (drawn as 1)\n",
                (unsigned long long)c.skinned, (unsigned long long)c.skinned_tinted, (unsigned long long)c.skinned_sphere,
                (unsigned long long)c.skinned_odd);
        fprintf(out, "[stats] vita gs skinned models' parts as one: %llu made, %llu left as they are; %llu draws for %llu of the game's\n",
                (unsigned long long)c.skin_lists_made, (unsigned long long)c.skin_lists_left, (unsigned long long)c.skin_groups,
                (unsigned long long)c.skin_batches);
        fprintf(out, "[stats] vita gs effects drawn together: %llu in %llu draws, %llu draws not made for want of memory; %llu meshes and %llu textures made ready ahead; the models hold %.1f of %.1f MB\n",
                (unsigned long long)c.effects_together, (unsigned long long)c.effect_groups, (unsigned long long)c.effects_lost,
                (unsigned long long)c.meshes_ahead, (unsigned long long)c.textures_ahead, double(meshes_arena_.used + meshes_more_.used) / 1048576.0,
                double(meshes_arena_.size + meshes_more_.size) / 1048576.0);
        fprintf(out, "[stats] vita gs effects: %llu draws; shadows: %llu draws, the stencil cleared for them %llu times; "
                     "%llu screen passes; %llu draws of the reflection's water, %llu of the weapon's trail; %llu meshes of the "
                     "reflection's world left out while its water was not on the screen, %llu draws of the mirror image cut "
                     "at its water; the chip asked after the water: seen in %llu frames, behind something in %llu, out of "
                     "the frame in %llu, no answer in %llu\n",
                (unsigned long long)c.effects, (unsigned long long)c.shadows, (unsigned long long)c.stencil_clears,
                (unsigned long long)c.passes, (unsigned long long)c.ripples, (unsigned long long)c.gs_strips,
                (unsigned long long)c.reflection_skipped, (unsigned long long)c.mirror_cuts, (unsigned long long)c.vis_passed,
                (unsigned long long)c.vis_hidden, (unsigned long long)c.vis_out, (unsigned long long)c.vis_none);
        fprintf(out, "[stats] vita gs the mirror image (the water's reflection): %llu draws handed over, %llu of them wholly out "
                     "of view; made in %llu frames, water drawn by the frame before's camera %llu times (KF4_REFLECTION_EVERY=1: never; "
                     "%llu with its memory written over since, %llu points behind that camera)\n",
                (unsigned long long)c.mirror_draws, (unsigned long long)c.mirror_out, (unsigned long long)c.mirror_made,
                (unsigned long long)c.mirror_kept, (unsigned long long)c.mirror_dead, (unsigned long long)c.mirror_behind);
        fprintf(out, "[stats] vita gs hidden behind walls (KF4_VITA_OCCLUSION=0: off): %llu creatures' and objects' draws asked "
                     "after, %llu answers, %llu of them nothing seen; %llu draws left out (%llu boxes drawn to ask again), "
                     "%llu shadows with them; %llu drawn partly in another scene (their answers not used)\n",
                (unsigned long long)c.occl_asked, (unsigned long long)c.occl_answers, (unsigned long long)c.occl_hidden,
                (unsigned long long)c.occl_skipped, (unsigned long long)c.occl_boxes, (unsigned long long)c.occl_shadows,
                (unsigned long long)c.occl_spoiled);
        fprintf(out, "[stats] vita gs: %llu frames times a colour read from themselves drawn as a product, %llu left out (the colour 128)\n",
                (unsigned long long)c.self_products, (unsigned long long)c.self_products_none);
        fprintf(out, "[stats] vita gs buffers read as textures: %llu draws read one, %llu copies of a frame, %llu of them for "
                     "draws that read the frame they are drawn into; %llu batches kept for a scene not open; the frame's "
                     "lines taken from a draw %llu times\n",
                (unsigned long long)c.surface_reads, (unsigned long long)c.surface_copies, (unsigned long long)c.snapshots,
                (unsigned long long)c.held, (unsigned long long)c.lines_from_draws);
        for (int i = 0; i < SURFACES; i++) {
            const Screen &sc = screens_[i];
            if (sc.pixels && sc.scenes) {
                fprintf(out, "[stats] vita gs buffer %d%s%s: FBP %u (blocks 0x%x), %.0fx%.0f in %ux%u: %llu scenes, read by %llu draws\n", i,
                        i < SCREENS ? " (a screen)" : i == SNAPSHOT ? " (a frame's copy for a draw into that frame)" : "",
                        sc.version ? " (a frame's later contents)" : "",
                        sc.fbp == 0xFFFFFFFFu ? 0 : sc.fbp, sc.fbp == 0xFFFFFFFFu ? 0 : sc.fbp * 32, sc.gw, sc.gh, sc.w, sc.h,
                        (unsigned long long)sc.scenes, (unsigned long long)sc.reads);
            }
        }
        for (const auto &[program, n] : c.programs_left) {
            fprintf(out, "[stats] vita gs not drawn yet: program 0x%x, %llu draws\n", program, (unsigned long long)n);
        }
        for (const auto &[fbp, n] : c.targets_left) {
            fprintf(out, "[stats] vita gs not drawn yet: into the buffer at 0x%x, %llu draws\n", fbp * 32,
                    (unsigned long long)n);
        }
        double scenes = double(std::max<uint64_t>(c.scenes, 1));
        fprintf(out,
                "[stats] vita gs time a scene: %.2f ms native draws, %.2f ms primitives, %.2f ms uploads, %.2f ms ending "
                "and showing\n",
                double(c.us_native) / 1000.0 / scenes, double(c.us_prims) / 1000.0 / scenes,
                double(c.us_uploads) / 1000.0 / scenes, double(c.us_scene) / 1000.0 / scenes);
        TextureStoreCounts t = store_.counts();
        fprintf(out, "[stats] vita gs texture store: %llu uploads (%.1f MB), %llu known, %llu more the same and not sent, %llu resolves, %llu decodes\n"
                     "[stats] vita gs uploads: %llu, %llu of them the same as what was there, %llu given to the store; textures "
                     "bound %llu times by their uploads' names, %llu by the store; %llu palette loads made, %llu late, %llu of pixels with no name; "
                     "%llu uploads with no name, %llu named over parts of blocks; TEX0's CLD 1 to 5: %llu %llu %llu %llu %llu\n"
                     "[stats] vita gs copies inside the GS's memory: %llu, %llu of them the same as what was there, %llu the "
                     "store's at once, %llu given to the store later\n",
                (unsigned long long)t.uploads, double(t.upload_bytes) / 1048576.0, (unsigned long long)t.uploads_known,
                (unsigned long long)c.uploads_same,
                (unsigned long long)t.resolves, (unsigned long long)t.decodes, (unsigned long long)c.uploads_all,
                (unsigned long long)c.uploads_same, (unsigned long long)owners_.counts().uploads_applied, (unsigned long long)c.bind_fast,
                (unsigned long long)c.bind_misses, (unsigned long long)c.clut_loads, (unsigned long long)c.clut_late,
                (unsigned long long)c.clut_unnamed, (unsigned long long)c.uploads_unnamed,
                (unsigned long long)c.uploads_parts, (unsigned long long)c.cld[1],
                (unsigned long long)c.cld[2], (unsigned long long)c.cld[3], (unsigned long long)c.cld[4],
                (unsigned long long)c.cld[5], (unsigned long long)c.copies, (unsigned long long)c.copies_same,
                (unsigned long long)c.copies_unnamed, (unsigned long long)owners_.counts().copies_applied);
        const BlockOwners::Counts &o = owners_.counts();
        fprintf(out, "[stats] vita gs, what the GS's blocks hold (KF4_VITA_BY_PLACE=0: by block): %llu signatures known by the last "
                     "writes, %llu made from the blocks; %llu writes put into the blocks' tables (%llu blocks), %llu written over "
                     "before that; %u rectangles; %llu palettes the same as TEX0's before; %llu uploads lost\n",
                (unsigned long long)o.keys_kept, (unsigned long long)o.keys_new, (unsigned long long)o.settled,
                (unsigned long long)o.settled_blocks, (unsigned long long)o.never_settled, unsigned(owners_.rects()),
                (unsigned long long)c.clut_again, (unsigned long long)o.lost);
        fprintf(out, "[stats] vita gs, straight from the uploads (KF4_VITA_STRAIGHT=0: by the store): %llu textures, %llu that could not "
                     "be; %llu looked at again for another palette; %llu palettes of %llu loaded\n",
                (unsigned long long)c.straight, (unsigned long long)c.straight_not, (unsigned long long)c.straight_looks,
                (unsigned long long)c.clut_straight, (unsigned long long)c.clut_loads);
    }

    // ---- GifEvents ------------------------------------------------------------------------------------
    void register_written(uint32_t address, uint64_t old_value, uint64_t new_value) override {
        if (old_value != new_value && state_register(address)) {
            state_changed();
        }
    }

    // A run's or a mesh's kept writes (RegOp), as GifFrontEnd::write would make them one by one: true when a register
    // that a set-up reads changed (the caller's state_changed, once)
    bool put_ops(OpSpan span, uint64_t fogcol = 0) {
        bool changed = false;
        for (uint32_t i = 0; i < span.count; i++) {
            const RegOp &op = op_pool_.ops[span.at + i];
            switch (op.kind) {
            case OP_STATE:
                changed |= front_.put(op.address, op.value);
                break;
            case OP_QUIET:
                front_.put(op.address, op.value);
                break;
            case OP_PRIM:
                front_.put_prim(op.value);
                break;
            case OP_FOGCOL_OF_DRAW:
                changed |= front_.put(gs_reg::fogcol, fogcol);
                break;
            default:
                front_.write(op.address, op.value);
                break;
            }
        }
        return changed;
    }

    // ---- The draws' kept lists of meshes (DrawList) -----------------------------------------------------------
    void lists_forget() {
        for (DrawList &l : lists_) {
            l = DrawList();
        }
    }

    // The list of a held draw's meshes: a kept one, or made. shadow: the draw is of silhouettes (program 0x5A0).
    DrawList &list_of(const RdHeld &held, bool shadow) {
        uint32_t h = held.count * 0x9E3779B1u + (shadow ? 1 : 0);
        for (uint32_t i = 0; i < held.count; i++) {
            h = (h ^ uint32_t(uintptr_t(held.meshes[i]) >> 3)) * 0x85EBCA6Bu;
        }
        const uint32_t place = (h ^ (h >> 15)) & (LISTS - 1);
        auto these = [&](const DrawList &l) {
            if (!l.valid || l.shadow != shadow || l.meshes.size() != held.count) {
                return false;
            }
            for (uint32_t i = 0; i < held.count; i++) {
                if (l.meshes[i].get() != held.meshes[i]) {
                    return false;
                }
            }
            return true;
        };
        DrawList &a = lists_[place], &b = lists_[place ^ 1];
        if (DrawList *kept = these(a) ? &a : these(b) ? &b : nullptr) {
            kept->used = uint32_t(counts_.scenes);
            counts_.lists_kept++;
            if (kept->drawn < MERGE_AFTER) {
                kept->drawn++;
            } else if (kept->drawn == MERGE_AFTER && merge_ && (merges_scene_ != counts_.scenes || merges_ < MERGES_A_SCENE)) {
                // (a few in a scene, so that a map just entered does not stop for all of its)
                merges_ = merges_scene_ == counts_.scenes ? merges_ + 1 : 1;
                merges_scene_ = counts_.scenes;
                kept->drawn++;
                merge_list(*kept);
            }
            return *kept;
        }
        DrawList &l = !a.valid ? a : !b.valid ? b : uint32_t(counts_.scenes) - a.used >= uint32_t(counts_.scenes) - b.used ? a : b;
        fetch_held(held);
        make_list(l, shadow);
        fetched_.clear();
        counts_.lists_made++;
        if (merge_ && !shadow && merged_.find(merged_key(l.meshes)) != merged_.end()) { // (merged ahead, or before it was let go)
            merge_list(l);
            l.drawn = MERGE_AFTER + 1;
            counts_.lists_ready++;
        }
        return l;
    }

    // A held draw's meshes, each with a hold of this thread's own (they outlive the slot in a kept list)
    void fetch_held(const RdHeld &held) {
        fetched_.clear();
        for (uint32_t i = 0; i < held.count; i++) {
            fetched_.push_back(held.meshes[i]->shared_from_this());
        }
    }

    // l from fetched_'s meshes: each one's GpuMesh, and whether they can all be left out as one
    void make_list(DrawList &l, bool shadow) {
        l = DrawList();
        l.shadow = shadow;
        l.used = uint32_t(counts_.scenes);
        l.meshes = fetched_;
        l.gpu.resize(fetched_.size());
        l.valid = true;
        l.whole = true;
        std::vector<uint64_t> textures, others;
        float least[3] = {0, 0, 0}, most[3] = {0, 0, 0};
        bool any = false;
        for (size_t i = 0; i < fetched_.size(); i++) {
            const RdMeshData &mesh = *fetched_[i];
            if (mesh.format != uint32_t(shadow ? RD_VF_SILHOUETTE : RD_VF_PACKED16)) {
                l.refused++;
                continue;
            }
            PORT_STAGE(ST_MESH);
            GpuMesh &g = mesh_of(mesh);
            ListMesh &e = l.gpu[i];
            e.g = &g;
            e.ok = g.ok;
            e.cullable = g.cullable;
            e.fogcol = g.fogcol;
            memcpy(e.box, g.box[0], sizeof(e.box));
            e.w = g.w;
            e.net = g.net;
            e.net_count = g.net_count;
            if (&g == &no_mesh_) {
                l.valid = false; // (no memory for it now: made again when the list is next asked for)
            }
            if (!g.ok) {
                continue; // (nothing of it is drawn or written)
            }
            if (!g.cullable || (any && g.w != l.w)) {
                l.whole = false;
                continue;
            }
            l.w = g.w;
            l.culled++;
            l.net_count += g.net_count;
            for (int k = 0; k < 3; k++) {
                const float lo = g.box[0][k] - g.box[0][k + 3], hi = g.box[0][k] + g.box[0][k + 3];
                least[k] = any ? std::min(least[k], lo) : lo;
                most[k] = any ? std::max(most[k], hi) : hi;
            }
            any = true;
            // (what the meshes leave in the registers one after the other: each the draw's FOGCOL, when it has one,
            // then its net writes. As GpuMesh::finish makes a mesh's from its runs': the textures' writes in order
            // but a repeat of the one before, then the last value of each other register)
            auto write = [&](uint64_t reg, uint64_t value, bool texture) {
                if (texture) {
                    size_t n = textures.size();
                    if (n < 2 || textures[n - 2] != reg || textures[n - 1] != value) {
                        textures.push_back(reg);
                        textures.push_back(value);
                    }
                    return;
                }
                for (size_t k = 0; k < others.size(); k += 2) {
                    if (others[k] == reg) {
                        others[k + 1] = value;
                        return;
                    }
                }
                others.push_back(reg);
                others.push_back(value);
            };
            if (g.fogcol) {
                write(gs_reg::fogcol, FOGCOL_OF_DRAW, false);
            }
            for (uint32_t k = 0; k < g.net.count; k++) {
                const RegOp op = op_pool_.ops[g.net.at + k];
                const uint32_t reg = op.address;
                // (a window's registers written: the next mesh's test would be against another window)
                if (reg == gs_reg::xyoffset_1 || reg == gs_reg::xyoffset_2 || reg == gs_reg::frame_1 || reg == gs_reg::frame_2 ||
                    reg == gs_reg::scissor_1 || reg == gs_reg::scissor_2 || (reg == gs_reg::fogcol && op.value == FOGCOL_OF_DRAW)) {
                    l.whole = false;
                }
                write(reg, op.value, reg == gs_reg::tex0_1 || reg == gs_reg::tex0_2 || reg == gs_reg::tex2_1 || reg == gs_reg::tex2_2 ||
                                         reg == gs_reg::texclut);
            }
        }
        if (!any) {
            l.whole = false;
        }
        if (!l.whole) {
            return;
        }
        for (int k = 0; k < 3; k++) {
            l.box[k] = (least[k] + most[k]) * 0.5f;
            l.box[k + 3] = (most[k] - least[k]) * 0.5f;
            // (the halves rounded: no smaller than the meshes' own boxes reach)
            while (l.box[k] - l.box[k + 3] > least[k] || l.box[k] + l.box[k + 3] < most[k]) {
                l.box[k + 3] = std::nextafter(l.box[k + 3], std::numeric_limits<float>::infinity());
            }
        }
        std::vector<RegOp> list;
        textures.insert(textures.end(), others.begin(), others.end());
        for (size_t k = 0; k + 1 < textures.size(); k += 2) {
            if (textures[k] == gs_reg::fogcol && textures[k + 1] == FOGCOL_OF_DRAW) {
                list.push_back(RegOp{0, gs_reg::fogcol, OP_FOGCOL_OF_DRAW});
            } else {
                add_op(list, textures[k], textures[k + 1]);
            }
        }
        l.net = op_pool_.keep(list);
    }

    static uint64_t merged_key(const std::vector<std::shared_ptr<const RdMeshData>> &meshes) {
        uint64_t key = meshes.size();
        for (const auto &mesh : meshes) {
            key = (key ^ mesh->id) * 0x9E3779B97F4A7C15ull;
            key ^= key >> 29;
        }
        return key;
    }

    // A part's meshes put together before it is seen (RD_PREPARE_LIST). A map just entered was drawn block by block, 4400
    // draws a frame for the 600 it has once its lists are merged, for the second that took
    void merge_ahead(const RdHeld &held) {
        fetch_held(held);
        if (merged_.find(merged_key(fetched_)) == merged_.end()) {
            DrawList l;
            make_list(l, false);
            merge_list(l);
            counts_.lists_ahead++;
        }
        fetched_.clear();
    }

    // l's meshes as one set of vertices and indices, and its stretches and pieces. Not when that saves no draw.
    void merge_list(DrawList &l) {
        const uint64_t key = merged_key(l.meshes);
        std::vector<uint64_t> ids;
        for (const auto &mesh : l.meshes) {
            ids.push_back(mesh->id);
        }
        auto [found, fresh] = merged_.try_emplace(key);
        Merged &m = found->second;
        m.used = uint32_t(counts_.scenes);
        if (!fresh) {
            l.merged = m.ok && m.ids == ids ? &m : nullptr;
            return;
        }
        m.ids = std::move(ids);
        uint32_t vertices = 0, indices = 0, runs = 0;
        for (size_t i = 0; i < l.gpu.size(); i++) {
            if (!l.gpu[i].g || !l.gpu[i].ok) {
                continue;
            }
            vertices += uint32_t(l.meshes[i]->vertices.size() / 16);
            for (const Run &run : l.gpu[i].g->runs) {
                indices += run.index_count;
                runs++;
            }
        }
        if (vertices == 0 || vertices > 64000 || indices == 0 || runs < 2) {
            return;
        }
        uint32_t at = 0;
        bool open = false; // (the last piece takes more)
        for (const ListMesh &e : l.gpu) {
            if (!e.g || !e.ok) {
                continue;
            }
            for (const Run &run : e.g->runs) {
                const Run *last = m.stretches.empty() ? nullptr : &m.stretches.back().run;
                if (!last || last->ops.at != run.ops.at || last->ops.count != run.ops.count || last->prim != run.prim ||
                    last->fogcol != run.fogcol || last->cullable != run.cullable || last->w != run.w ||
                    (last->amin >= 128) != (run.amin >= 128)) {
                    m.stretches.push_back(Stretch());
                    m.stretches.back().run = run;
                    m.stretches.back().first_piece = uint32_t(m.pieces.size());
                    open = false;
                }
                Stretch &stretch = m.stretches.back();
                stretch.blocks++;
                stretch.run.amin = std::min(stretch.run.amin, run.amin);
                stretch.run.amax = std::max(stretch.run.amax, run.amax);
                if (run.index_count == 0) {
                    continue;
                }
                if (!open) {
                    m.pieces.push_back(Piece());
                    memcpy(m.pieces.back().box, run.box[0], sizeof(run.box[0]));
                    m.pieces.back().first_index = at;
                    stretch.pieces++;
                } else {
                    around(m.pieces.back().box, run.box[0]);
                }
                at += run.index_count;
                m.pieces.back().index_count += run.index_count;
                open = m.pieces.back().index_count < PIECE_INDICES;
            }
        }
        if (m.stretches.size() == runs) {
            m.stretches.clear();
            m.pieces.clear();
            return;
        }
        uint8_t *v = static_cast<uint8_t *>(take_mesh(vertices * MESH_VERTEX, 16));
        uint16_t *x = static_cast<uint16_t *>(take_mesh(indices * 2, 4));
        if (!v || !x) {
            reset_wanted_ = true; // (which lets go of merged_ too)
            return;
        }
        m.vertices = v;
        m.indices = x;
        m.vertex_bytes = vertices * MESH_VERTEX;
        m.index_bytes = indices * 2;
        uint32_t base = 0;
        for (size_t i = 0; i < l.gpu.size(); i++) {
            if (!l.gpu[i].g || !l.gpu[i].ok) {
                continue;
            }
            const GpuMesh &g = *l.gpu[i].g;
            const uint32_t n = uint32_t(l.meshes[i]->vertices.size() / 16);
            memcpy(v + size_t(base) * MESH_VERTEX, g.vertices, size_t(n) * MESH_VERTEX);
            for (const Run &run : g.runs) {
                for (uint32_t k = 0; k < run.index_count; k++) {
                    *x++ = uint16_t(base + g.indices[run.first_index + k]);
                }
            }
            base += n;
        }
        m.ok = true;
        l.merged = &m;
        counts_.lists_merged++;
        counts_.merged_bytes += vertices * MESH_VERTEX + indices * 2;
    }

    // TEX0 written: its load of the CLUT buffer. Each batch of a map writes TEX0, so the load is not made here: it
    // is named by what it reads (TEX0's fields and the uploads that own the palette's blocks: clut_id_) and kept as
    // owed. The store makes it (flush_clut) only when a texture not met before needs the colours.
    // (Not exact in two cases, neither met in the game: an upload over the palette between TEX0's write and the
    // draw of a texture not met before, counted as late; and a 16-entry load whose part of the buffer a later TEX0
    // that loads nothing reads after another part was loaded.)
    void texture_written(uint32_t context, uint64_t tex0, uint64_t texclut) override {
        Stage stage(ST_TEXW);
        // (a draw's set-up kept reads the texture it was made with: TEX0 is not among register_written's, so a new
        // one ends it here, whatever its format. Only a palette's load did: the game-over screen's grave, 24 bits,
        // drawn after the 8-bit "Quit to Title", was drawn with that, stretched over the grave's square)
        const uint64_t texture = tex0 & ~(uint64_t(7) << 61); // (CLD: a palette's load, not another texture)
        if (texture != tex0_seen_[context & 1]) {
            tex0_seen_[context & 1] = texture;
            state_changed();
        }
        uint32_t psm = bits(tex0, 20, 6), cld = bits(tex0, 61, 3);
        if (!indexed_psm(psm) || cld == 0 || cld > 5) {
            return; // (as TextureStore::load_clut: nothing loaded)
        }
        // CLD 2 and 3 load and set CBP0 or CBP1; 4 and 5 load only when CBP is not CBP0's or CBP1's, and set it.
        // (Kept here, not in the store, which is given every load as CLD 1: it does not see the loads never owed)
        uint32_t cbp = bits(tex0, 37, 14);
        counts_.cld[cld]++;
        if (cld >= 2) {
            uint32_t &kept = cbp_[cld & 1];
            if (cld >= 4 && kept == cbp) {
                return;
            }
            kept = cbp;
        }
        tex0 = (tex0 & ~(uint64_t(7) << 61)) | uint64_t(1) << 61;
        // (what a load reads of TEX0: PSM for the count of entries, CBP, CPSM, CSM and CSA)
        const uint64_t reads = tex0 & (uint64_t(0x3F) << 20 | uint64_t(0xFFFFFF) << 37);
        if (by_place_ && reads == clut_reads_ && texclut == clut_reads_texclut_ && clut_reads_epoch_ == owners_.epoch() &&
            clut_reads_id_ == clut_id_) {
            counts_.clut_again++;
            return; // (the last load's words, and nothing written since: the buffer holds this already)
        }
        uint64_t sig = 0;
        if (!bits(tex0, 55, 1)) { // (CSM1: 16 by 16 pixels, or 8 by 2)
            bool all = psm == 0x13 || psm == 0x1B;
            sig = signature(rect_blocks(cbp, 1, bits(tex0, 51, 4), 0, 0, all ? 16 : 8, all ? 16 : 2));
        }
        if (!sig) { // (pixels no upload here names: the store's load, now)
            uint64_t t0 = times_every_ ? now_us() : 0;
            counts_.clut_unnamed++;
            if (log_targets_) {
                note_once(mix(0x0C10, tex0 >> 37), "a palette of pixels with no name: CBP 0x%x CPSM %u CSM %u CSA %u, PSM 0x%x", cbp,
                          bits(tex0, 51, 4), bits(tex0, 55, 1), bits(tex0, 56, 5), psm);
            }
            clut_pending_ = false;
            flush_uploads();
            if (store_.load_clut(tex0, texclut)) {
                clut_id_ = mix(++clut_serial_, 0x51ED270B) & ~uint64_t(1);
                state_changed();
            }
            feed_parts_[2] += times_every_ ? now_us() - t0 : 0;
            return;
        }
        uint64_t id = mix(mix(reads, texclut), sig) | 1;
        clut_reads_ = reads;
        clut_reads_texclut_ = texclut;
        clut_reads_epoch_ = owners_.epoch();
        clut_reads_id_ = id;
        if (id == clut_id_) {
            return; // (the buffer holds this already)
        }
        clut_pending_ = true;
        clut_tex0_ = tex0;
        clut_texclut_ = texclut;
        clut_sig_ = sig;
        clut_id_ = id;
        state_changed();
    }

    static bool indexed_psm(uint32_t psm) {
        return psm == 0x13 || psm == 0x14 || psm == 0x1B || psm == 0x24 || psm == 0x2C;
    }

    void flush_clut() {
        Stage stage(ST_UPLOADS);
        if (clut_pending_) {
            clut_pending_ = false;
            bool all = bits(clut_tex0_, 20, 6) == 0x13 || bits(clut_tex0_, 20, 6) == 0x1B;
            BlockOwners::Rect &at = rect_blocks(bits(clut_tex0_, 37, 14), 1, bits(clut_tex0_, 51, 4), 0, 0, all ? 16 : 8, all ? 16 : 2);
            if (signature(at) != clut_sig_) {
                counts_.clut_late++;
            }
            counts_.clut_loads++;
            std::array<uint32_t, 256> pixels;
            if (straight_ && owners_.uploads_of(at, texels_from_) &&
                straight_palette(bits(clut_tex0_, 51, 4), all, at.at, texels_from_, pixels)) {
                counts_.clut_straight++;
                store_.load_clut_pixels(clut_tex0_, pixels);
                return;
            }
            flush_uploads();
            Stage storing(ST_STORE);
            store_.load_clut(clut_tex0_, clut_texclut_);
        }
    }

    void primitive(const GifPrimitive &p) override {
        uint64_t t0 = clock_us();
        add_primitive(p);
        counts_.us_prims += clock_us() - t0;
    }

    // A strip whole (the menus' models: 3,000 triangles a frame, each corner of them made three times over before): its
    // first triangle as any, which finds the set-up and begins the batch, and the rest with each vertex made once.
    // KF4_VITA_STRIPS=0: each triangle by itself, as it was
    void strip(uint32_t prim, std::span<const GifVertex> g) override {
        static const bool whole = !getenv("KF4_VITA_STRIPS") || atoi(getenv("KF4_VITA_STRIPS")) != 0;
        const size_t triangles = g.size() - 2;
        if (!whole || pass_ || pass_skip_) {
            GifEvents::strip(prim, g);
            return;
        }
        const uint64_t t0 = clock_us();
        Stage stage(ST_PRIMS);
        bool made = false;
        for (size_t i = 0; i < triangles;) {
            const uint32_t room = prim_first_ ? (32760u - std::min(prim_count_, 32760u)) / 3u : 0;
            if (i == 0 || room == 0) {
                GifPrimitive p;
                p.shape = PrimitiveShape::triangle;
                p.prim = prim;
                p.vertex_count = 3;
                p.vertices = {g[i], g[i + 1], g[i + 2]};
                add_primitive(p);
                i++;
                if (prim_state_ && !prim_setup_.draw) {
                    break; // (nor is any other of them)
                }
                if (!prim_first_ || prim_held_ || (bits(prim, 4, 1) && (bits(prim, 8, 1) || (prim_setup_.variant & F_SURF)))) {
                    GifEvents::strip(prim, g.subspan(i)); // (not the usual: each by itself)
                    break;
                }
                continue;
            }
            if (!made) {
                strip_vertices(prim, g);
                made = true;
            }
            const uint32_t k = uint32_t(std::min<size_t>(room, triangles - i));
            uint8_t *v = static_cast<uint8_t *>(take_prims(k * 3 * PRIM_VERTEX, 4));
            if (!v || v != prim_first_ + size_t(prim_count_) * PRIM_VERTEX) {
                flush_prims();
                if (!v) {
                    break; // (the scene's memory for primitives is full)
                }
                prim_first_ = v;
            }
            const bool smooth = bits(prim, 3, 1) != 0;
            const uint8_t *from = strip_made_.data() + i * PRIM_VERTEX;
            for (uint32_t t = 0; t < k; t++, v += 3 * PRIM_VERTEX, from += PRIM_VERTEX) {
                memcpy(v, from, 3 * PRIM_VERTEX);
                if (!smooth) { // (all of it the last corner's colour)
                    memcpy(v + 28, from + 2 * PRIM_VERTEX + 28, 4);
                    memcpy(v + PRIM_VERTEX + 28, from + 2 * PRIM_VERTEX + 28, 4);
                }
            }
            prim_count_ += k * 3;
            counts_.prims += k;
            i += k;
        }
        counts_.us_prims += clock_us() - t0;
    }

    // (a strip's vertices as add_primitive makes a triangle's: the same sums in the same order, to the bit)
    void strip_vertices(uint32_t prim, std::span<const GifVertex> vertices) {
        static const bool z32_steps = !getenv("KF4_VITA_GS_Z32") || atoi(getenv("KF4_VITA_GS_Z32")) != 0;
        const Setup &s = prim_setup_;
        const float ofx = s.ofx, ofy = s.ofy, to_x = 2.0f / s.gw, to_y = 2.0f / s.gh, zmax = s.zmax;
        const bool on_screen = s.screen < SCREENS, z32 = z32_steps && s.zmax > 16777215.0f;
        const bool mapped = bits(prim, 4, 1) != 0, read = mapped && s.texture;
        const float sx = read ? s.texture->sx : 0.0f, sy = read ? s.texture->sy : 0.0f;
        const float ox = read ? s.texture->ox : 0.0f, oy = read ? s.texture->oy : 0.0f;
        if (strip_made_.size() < vertices.size() * PRIM_VERTEX) {
            strip_made_.resize(vertices.size() * PRIM_VERTEX);
        }
        uint8_t *v = strip_made_.data();
        for (const GifVertex &g : vertices) {
            float f[7], xg = float(g.x) / 16.0f, yg = float(g.y) / 16.0f, w = 1.0f;
            f[4] = f[5] = 0.0f;
            if (read) {
                const float q = g.q != 0.0f && std::isfinite(g.q) ? g.q : 1.0f;
                f[4] = g.s / q * sx + ox;
                f[5] = g.t / q * sy + oy;
            }
            if (on_screen && xg == ofx) {
                xg -= 0.5f;
            }
            if (on_screen && yg == ofy) {
                yg -= 0.5f;
            }
            if (mapped && g.q > 0.0f && std::isfinite(g.q)) {
                w = 1.0f / g.q;
            }
            f[0] = ((xg - ofx + 0.5f) * to_x - 1.0f) * w;
            f[1] = (1.0f - (yg - ofy + 0.5f) * to_y) * w;
            if (z32) { // (add_primitive has why)
                const double step = g.z < 4096u ? double(g.z) : 4096.0 + double(g.z - 4096u) * (16773119.0 / 4294963199.0);
                f[2] = (float(uint32_t(step)) * (1.0f / 8388608.0f) - 1.0f) * w;
            } else {
                f[2] = (std::min(float(g.z), zmax) / zmax * 2.0f - 1.0f) * w;
            }
            f[3] = w;
            f[6] = float(g.fog) / 255.0f;
            memcpy(v, f, sizeof(f));
            memcpy(v + 28, &g.rgba, 4);
            v += PRIM_VERTEX;
        }
    }

    void image_upload(const TransferRegisters &t, std::span<const uint8_t> bytes, UploadEnd) override {
        uploaded(t, bytes, 0xFFFFFFFFu);
    }
    void image_upload_known(const TransferRegisters &t, std::span<const uint8_t> bytes, uint32_t block) override {
        uploaded(t, bytes, block);
    }

    void local_copy(const TransferRegisters &t) override {
        Stage stage(ST_UPLOADS);
        uint64_t t0 = times_every_ ? now_us() : 0;
        {
            // (KF4_VITA_GS_LOG_COPIES=N: the copies inside the GS's memory from scene N, 80 lines)
            static const uint64_t from = getenv("KF4_VITA_GS_LOG_COPIES") ? strtoull(getenv("KF4_VITA_GS_LOG_COPIES"), nullptr, 0) : 0;
            static int lines;
            if (from && counts_.scenes >= from && lines < 80) {
                lines++;
                BlockOwners::Rect &src = rect_blocks(bits(t.bitbltbuf, 0, 14), bits(t.bitbltbuf, 16, 6), bits(t.bitbltbuf, 24, 6),
                                                bits(t.trxpos, 0, 11), bits(t.trxpos, 16, 11), bits(t.trxreg, 0, 12),
                                                bits(t.trxreg, 32, 12));
                uint64_t ssig = signature(src);
                BlockOwners::Rect &dst = rect_blocks(bits(t.bitbltbuf, 32, 14), bits(t.bitbltbuf, 48, 6), bits(t.bitbltbuf, 56, 6),
                                                bits(t.trxpos, 32, 11), bits(t.trxpos, 48, 11), bits(t.trxreg, 0, 12),
                                                bits(t.trxreg, 32, 12));
                fprintf(stderr, "[vita gs] scene %llu copy: %#x (bw %u, psm %#x) at %u,%u to %#x (bw %u, psm %#x) at %u,%u, %ux%u; "
                                "the source's signature %016llx, the destination's %016llx, %u uploads not yet the store's\n",
                        (unsigned long long)counts_.scenes, bits(t.bitbltbuf, 0, 14), bits(t.bitbltbuf, 16, 6),
                        bits(t.bitbltbuf, 24, 6), bits(t.trxpos, 0, 11), bits(t.trxpos, 16, 11), bits(t.bitbltbuf, 32, 14),
                        bits(t.bitbltbuf, 48, 6), bits(t.bitbltbuf, 56, 6), bits(t.trxpos, 32, 11), bits(t.trxpos, 48, 11),
                        bits(t.trxreg, 0, 12), bits(t.trxreg, 32, 12), (unsigned long long)ssig,
                        (unsigned long long)signature(dst), owners_.waiting());
            }
        }
        if (log_targets_) {
            note_once(mix(mix(t.bitbltbuf, t.trxpos), t.trxreg),
                      "copy: 0x%x (bw %u, psm 0x%x) at %u,%u to 0x%x (bw %u, psm 0x%x) at %u,%u, %ux%u, TRXPOS %016llx", bits(t.bitbltbuf, 0, 14),
                      bits(t.bitbltbuf, 16, 6), bits(t.bitbltbuf, 24, 6), bits(t.trxpos, 0, 11), bits(t.trxpos, 16, 11),
                      bits(t.bitbltbuf, 32, 14), bits(t.bitbltbuf, 48, 6), bits(t.bitbltbuf, 56, 6), bits(t.trxpos, 32, 11),
                      bits(t.trxpos, 48, 11), bits(t.trxreg, 0, 12), bits(t.trxreg, 32, 12), (unsigned long long)t.trxpos);
        }
        {
            // A frame copied whole to somewhere else in the GS's memory (GsDraw_CopyFrame: under water, the MP drain, a
            // map change's fade): the buffer the frame was drawn in copied to one for there, by the chip
            uint32_t sbp = bits(t.bitbltbuf, 0, 14), sbw = bits(t.bitbltbuf, 16, 6), dbp = bits(t.bitbltbuf, 32, 14);
            uint32_t dbw = bits(t.bitbltbuf, 48, 6), down = 0;
            // (TRXPOS's places only: its bits 59 and 60 are the order the pixels are copied in, which the game sets)
            if (sbw == 10 && dbw == 10 && bits(t.trxreg, 0, 12) == 640 && bits(t.trxreg, 32, 12) >= 224 &&
                (t.trxpos & 0x07FF07FF07FF07FFull) == 0 && dbp % 32 == 0) {
                int from = source_surface(sbp, sbw, down);
                if (from >= 0 && down == 0) {
                    state_changed();
                    int to = screen_frame(dbp / 32, 10) ? screen_of(dbp / 32, true) : other_surface(dbp / 32, 10, 4, 640, 448);
                    if (to >= 0 && to != from) {
                        screens_[to].gh = screens_[from].gh;
                        copy_surface(from, to);
                        feed_parts_[0] += times_every_ ? now_us() - t0 : 0;
                        return;
                    }
                    counts_.frame_copies_lost++;
                    if (log_targets_) {
                        note_once(mix(t.bitbltbuf, 0x51), "a frame's copy to 0x%x not made: from buffer %d, no buffer for it (%d)", dbp,
                                  from, to);
                    }
                } else {
                    counts_.frame_copies_lost++;
                    if (log_targets_) {
                        note_once(mix(t.bitbltbuf, 0x52), "a frame's copy from 0x%x to 0x%x not made: the frame is not a buffer's "
                                  "(%d, %u rows down)", sbp, dbp, from, down);
                    }
                }
            }
            const BlockOwners::Rect &dst = rect_blocks(dbp, dbw, bits(t.bitbltbuf, 56, 6), bits(t.trxpos, 32, 11),
                                                       bits(t.trxpos, 48, 11), bits(t.trxreg, 0, 12), bits(t.trxreg, 32, 12));
            if (!dst.at.empty()) {
                written_over(dst.lo, dst.hi);
            }
        }
        local_copied(t);
        feed_parts_[0] += times_every_ ? now_us() - t0 : 0;
    }

    void local_to_host(const TransferRegisters &t) override {
        TransferRegs regs = {t.bitbltbuf, t.trxpos, t.trxreg};
        fifo_.clear();
        fifo_at_ = 0;
        flush_clut();
        flush_uploads();
        if (!store_.read_back(regs, fifo_)) {
            store_.read_back_uploads(regs, fifo_);
        }
    }

    // The clock for the times --stats and KF4_VITA_GS_TIMES print, and 0 without them: reading it takes 0.8 us, and a
    // read before and after each native draw, primitive and upload was 0.7 ms a vblank at a full map
    uint64_t clock_us() const { return timed_ ? now_us() : 0; }
    void timed(bool on) { timed_ = on || times_every_ != 0; }

    void native_draw(uint64_t value) override {
        switch (RD_ND_COMMAND(value)) {
        case RD_ND_DRAW: {
            uint64_t t0 = clock_us();
            if (prim_count_ != 0 || effects_waiting_ == 0) { // (an effect may join those that wait: draw_native)
                flush_prims();
            }
            {
                // (KF4_VITA_GS_SLOW=us: a native draw that took longer, said once for each program and mesh)
                static const uint64_t slow = getenv("KF4_VITA_GS_SLOW") ? strtoull(getenv("KF4_VITA_GS_SLOW"), nullptr, 0) : 0;
                uint64_t t0 = slow ? now_us() : 0;
                slow_program_ = slow_mesh_ = slow_meshes_ = slow_batches_ = slow_ad_ = 0;
                draw_native(value);
                if (slow && now_us() - t0 >= slow) {
                    // (once more for each 256 vblanks: what is slow every frame, not only when first met)
                    note_once(mix(0x510 + (vblanks_ >> 8), mix(slow_program_, slow_mesh_)),
                              "a native draw of %llu us: program 0x%x, %u meshes (the first %llx), %u batches, %u A+D writes in them",
                              (unsigned long long)(now_us() - t0), unsigned(slow_program_), unsigned(slow_meshes_),
                              (unsigned long long)slow_mesh_, unsigned(slow_batches_), unsigned(slow_ad_));
                }
            }
            counts_.us_native += clock_us() - t0;
            break;
        }
        case RD_ND_FRAME:
            rd_consumer_frame(value);
            break;
        default:
            break;
        }
    }

    void upload_again(uint64_t) override {}
    void menu_model(uint64_t value) override {
        const uint64_t t0 = clock_us();
        flush_prims();
        draw_menu_model(*reinterpret_cast<const PortMenuModel *>(uintptr_t(value)));
        counts_.us_native += clock_us() - t0;
    }
    // The game's marks in its frame (game/frame_interp.c; sent with --frame-rate 60): around the pieces its near cut
    // makes of a map record's triangles (FRAME_ONLY), which are the frame's alone: the chip cuts the mesh's own
    // triangles at the picture's camera
    void frame_mark(uint64_t value) override {
        if (uint32_t(value >> 32) == PORT_FRAME_INTERP_MIRROR) {
            mirror_world();
            return;
        }
        if (!between_on_) {
            return;
        }
        if (uint32_t(value >> 32) == PORT_FRAME_INTERP_HEADER && uint32_t(value) == PORT_FRAME_INTERP_END) {
            mark_seen_ = true;
            finish_split(); // (the world is whole: the HUD and what follows at the whole size)
            return;
        }
        static const bool pieces = getenv("KF4_VITA_BETWEEN_PIECES") != nullptr; // (the pieces in the pictures too)
        if (uint32_t(value >> 32) == PORT_FRAME_INTERP_FRAME_ONLY && !pieces) {
            flush_prims();
            if (uint32_t(value) != 0) {
                tape_pause(2);
            } else {
                tape_resume(2);
            }
        }
    }
    void widescreen(uint64_t) override {}
    void gs_sync(uint32_t, uint64_t) override {}
    void kick_numbered(const GifVertex &, uint32_t) override {}

private:
    // (KF4_VITA_GS_LOG_TARGETS=1: each kind of draw into another buffer, read of a frame, upload into a wide buffer
    // and copy, once, with the scene and the vblank it was first met at)
    __attribute__((format(printf, 3, 4))) void note_once(uint64_t key, const char *format, ...) {
        if (noted_.size() >= 600 || !noted_.insert(key).second) {
            return;
        }
        char text[512];
        va_list args;
        va_start(args, format);
        vsnprintf(text, sizeof(text), format, args);
        va_end(args);
        fprintf(stderr, "[vita gs] vblank %llu scene %llu: %s\n", (unsigned long long)vblanks_,
                (unsigned long long)counts_.scenes, text);
    }

    void state_changed() {
        flush_prims();
        prim_state_ = false;
    }

    // The blocks a rectangle of a buffer is in, and what they hold: by the uploads that own them (block_owners.h)
    BlockOwners::Rect &rect_blocks(uint32_t bp, uint32_t bw, uint32_t psm, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h) {
        return owners_.rect(bp, bw, psm, x0, y0, w, h);
    }
    uint64_t signature(BlockOwners::Rect &r) { return owners_.signature(r); }

    // A copy inside the GS's memory. The game scrolls a texture this way (a map's water: the texture sent again, copied
    // whole to a spare place and back in two parts, a pixel further each time), and the store makes a copy as a
    // read of the source and an upload of the result: 3 ms each on a Vita, 17 ms a scene at map 9. So a copy is kept as
    // the uploads are: what it writes is named by what it reads and its registers, and the store is given it, after all
    // that was sent before it, only when a texture not met before is drawn.
    void local_copied(const TransferRegisters &t) {
        const uint32_t w = bits(t.trxreg, 0, 12), h = bits(t.trxreg, 32, 12);
        BlockOwners::Rect &src = rect_blocks(bits(t.bitbltbuf, 0, 14), bits(t.bitbltbuf, 16, 6), bits(t.bitbltbuf, 24, 6),
                                             bits(t.trxpos, 0, 11), bits(t.trxpos, 16, 11), w, h);
        BlockOwners::Rect &dst = rect_blocks(bits(t.bitbltbuf, 32, 14), bits(t.bitbltbuf, 48, 6), bits(t.bitbltbuf, 56, 6),
                                             bits(t.trxpos, 32, 11), bits(t.trxpos, 48, 11), w, h);
        const TransferRegs regs = {t.bitbltbuf, t.trxpos, t.trxreg};
        counts_.copies++;
        const uint64_t name = owners_.copy_name(src, dst, regs);
        if (!name) { // (the store's at once; what it wrote is not known here)
            counts_.copies_unnamed++;
            state_changed();
            flush_clut();
            flush_uploads();
            store_.copied(regs);
            owners_.write_unnamed(dst);
            return;
        }
        if (dst.whole && owners_.holds(dst, name)) {
            counts_.copies_same++;
            return;
        }
        state_changed();
        if (owners_.copies_full()) { // (copies of copies with no end: the store's from here)
            flush_clut();
            flush_uploads();
        }
        owners_.copy(src, dst, regs, name);
    }

    // The uploads and copies the store has not had yet, in their order
    void flush_uploads() {
        Stage stage(ST_UPLOADS);
        if (owners_.anything_to_flush()) {
            owners_.settle_all();
            Stage storing(ST_STORE);
            owners_.flush();
        }
    }

    // (an upload not settled yet has the block's id only: known_uploads.h, block_owners.h)
    void known_upload_forgotten(uint32_t) override {
        Stage stage(ST_UPLOADS);
        owners_.settle_all();
        blocks_forgotten_ = true;
    }

    // The game sends the textures a frame draws with again each frame, many to the same place in turn: a map's
    // packs, each model's, then the map's again. An upload the port named (known_uploads.h), or a small one (a
    // palette) by its bytes, of whole blocks, is kept here by a token and the blocks it owns. Sent again over the
    // blocks it still owns it changes nothing. A texture is then known by the tokens of its blocks (bind), and the
    // store is given the uploads (flush_uploads) only when a texture not met before is drawn.
    void uploaded(const TransferRegisters &t, std::span<const uint8_t> bytes, uint32_t block) {
        Stage stage(ST_UPLOADS);
        uint64_t t0 = clock_us();
        uint32_t dbp = bits(t.bitbltbuf, 32, 14);
        BlockOwners::Rect &blocks = rect_blocks(dbp, bits(t.bitbltbuf, 48, 6), bits(t.bitbltbuf, 56, 6), bits(t.trxpos, 32, 11),
                                                bits(t.trxpos, 48, 11), bits(t.trxreg, 0, 12), bits(t.trxreg, 32, 12));
        counts_.uploads_all++;
        if (log_scene_ && counts_.scenes >= log_scene_ && log_lines_ < 400) {
            log_lines_++;
            fprintf(stderr, "[vita gs] scene %llu upload: DBP 0x%x DBW %u PSM 0x%x at %u,%u %ux%u, %u bytes, block %d, %u blocks\n",
                    (unsigned long long)counts_.scenes, dbp, bits(t.bitbltbuf, 48, 6), bits(t.bitbltbuf, 56, 6),
                    bits(t.trxpos, 32, 11), bits(t.trxpos, 48, 11), bits(t.trxreg, 0, 12), bits(t.trxreg, 32, 12),
                    unsigned(bytes.size()), int(block), unsigned(blocks.at.size()));
        }
        // (a whole picture as wide as a frame, at a page's start: a frame's, though none was drawn or shown there yet.
        // The fade from the title to the first loading screen's picture reads it before it is shown.)
        const bool picture = bits(t.bitbltbuf, 56, 6) == 0 && bits(t.bitbltbuf, 48, 6) == 10 && bits(t.trxpos, 32, 11) == 0 &&
                             bits(t.trxpos, 48, 11) == 0 && bits(t.trxreg, 0, 12) == 640 && bits(t.trxreg, 32, 12) >= 224 &&
                             bits(t.trxreg, 32, 12) <= 512;
        if (picture && dbp % 32 == 0 && screen_of(dbp / 32, false) < 0) {
            flush_prims();
            int slot = screen_of(dbp / 32, true);
            screens_[slot].live = false;
            screens_[slot].gh = float(bits(t.trxreg, 32, 12));
        }
        const int frame = dbp % 32 == 0 ? screen_of(dbp / 32, false) : -1;
        const bool frame_live = frame >= 0 && screens_[frame].live;
        if (frame >= 0) {
            counts_.frame_uploads++;
        }
        if (!blocks.at.empty()) {
            written_over(blocks.lo, blocks.hi);
        }
        if (frame >= 0 && bits(t.bitbltbuf, 56, 6) == 0 && bits(t.bitbltbuf, 48, 6) == screens_[frame].fbw && !blocks.at.empty()) {
            screens_[frame].live = frame_live; // (as it was: frame_upload asks)
            if (frame_upload(frame, bits(t.trxpos, 32, 11), bits(t.trxpos, 48, 11), bits(t.trxreg, 0, 12), bits(t.trxreg, 32, 12),
                             bytes)) {
                // (the blocks are no upload's any more: a texture there is the buffer, or the store's old pixels)
                owners_.write_unnamed(blocks);
                counts_.us_uploads += clock_us() - t0;
                return;
            }
            screens_[frame].live = false;
        }
        if (log_targets_ && (bits(t.bitbltbuf, 48, 6) >= 8 || dbp >= 0x2BC0)) {
            note_once(mix(mix(t.bitbltbuf >> 32, t.trxpos >> 32), t.trxreg),
                      "upload: DBP 0x%x DBW %u PSM 0x%x at %u,%u %ux%u, %u bytes", dbp, bits(t.bitbltbuf, 48, 6),
                      bits(t.bitbltbuf, 56, 6), bits(t.trxpos, 32, 11), bits(t.trxpos, 48, 11), bits(t.trxreg, 0, 12),
                      bits(t.trxreg, 32, 12), unsigned(bytes.size()));
        }
        // (an upload of no known block is named by its bytes, whatever its size: a picture of 1 MB takes 2 ms to
        // hash, and the same one sent again is then not sent to the store, which takes far longer)
        if (blocks.at.empty()) { // (no block: a format or a size the GS does not have, the store's to refuse)
            counts_.uploads_unnamed++;
            if (log_targets_) {
                note_once(mix(0x0BAD, mix(mix(t.bitbltbuf >> 32, t.trxpos >> 32), t.trxreg)),
                          "an upload with no name: DBP 0x%x DBW %u PSM 0x%x at %u,%u %ux%u, %u bytes, block %d", dbp,
                          bits(t.bitbltbuf, 48, 6), bits(t.bitbltbuf, 56, 6), bits(t.trxpos, 32, 11), bits(t.trxpos, 48, 11),
                          bits(t.trxreg, 0, 12), bits(t.trxreg, 32, 12), unsigned(bytes.size()), int(block));
            }
            state_changed();
            flush_clut();
            flush_uploads();
            store_.upload({t.bitbltbuf, t.trxpos, t.trxreg}, bytes);
            owners_.write_unnamed(blocks);
            feed_parts_[3] += clock_us() - t0;
            counts_.us_uploads += clock_us() - t0;
            return;
        }
        uint64_t h = block;
        if (block == 0xFFFFFFFFu) {
            const bool large = bytes.size() >= 16384; // (timed whatever the run: two clock reads for 16 KB and over)
            const uint64_t from = large ? now_us() : 0;
            Stage hashing(ST_HASH);
            h = hash_upload(bytes.data(), bytes.size()) | uint64_t(1) << 63;
            if (large) {
                counts_.us_hashed += now_us() - from;
                counts_.bytes_hashed += bytes.size();
                counts_.uploads_hashed++;
            }
        }
        const uint64_t bytes_name = h;
        h = BlockOwners::upload_name(h, {t.bitbltbuf, t.trxpos, t.trxreg});
        if (owners_.holds(blocks, h)) {
            counts_.uploads_same++;
            feed_parts_[3] += clock_us() - t0;
            counts_.us_uploads += clock_us() - t0;
            return;
        }
        state_changed();
        BlockOwners::Bytes kept_bytes; // (a known block's are found by its id when they are needed)
        if (block == 0xFFFFFFFFu) {
            // (a large picture with these bytes sent a moment ago is kept: the title screen sends two in turn, 1.5 MB
            // each vblank, and a copy of each took as long as the hash)
            const bool large = bytes.size() >= 16384;
            auto kept = large ? recent_.find(bytes_name) : recent_.end();
            if (kept != recent_.end() && kept->second->size() == bytes.size()) {
                kept_bytes = kept->second;
                counts_.uploads_kept++;
            } else {
                const uint64_t from = large ? now_us() : 0;
                kept_bytes = std::make_shared<const std::vector<uint8_t>>(bytes.begin(), bytes.end());
                if (large) {
                    counts_.us_copied += now_us() - from;
                    counts_.bytes_copied += bytes.size();
                    if (recent_bytes_ + bytes.size() > RECENT_BYTES) {
                        recent_.clear();
                        recent_bytes_ = 0;
                    }
                    recent_[bytes_name] = kept_bytes;
                    recent_bytes_ += bytes.size();
                }
            }
        }
        counts_.uploads_parts += !blocks.whole;
        owners_.upload(blocks, {t.bitbltbuf, t.trxpos, t.trxreg}, h, block, bytes.size(), std::move(kept_bytes));
        feed_parts_[3] += clock_us() - t0;
        counts_.us_uploads += clock_us() - t0;
    }

    // ---- Programs -------------------------------------------------------------------------------------
    bool make_vertex_program(VertexProgram &v, const std::string &source, const SceGxmVertexAttribute *attributes,
                             const char *const *names, uint32_t count, uint32_t stride) {
        v.gxp = compile(source, SHARK_VERTEX_SHADER);
        SceGxmShaderPatcherId id;
        if (!v.gxp || sceGxmShaderPatcherRegisterProgram(patcher_, v.gxp, &id) < 0) {
            return false;
        }
        SceGxmVertexAttribute a[4];
        uint32_t used = 0;
        for (uint32_t i = 0; i < count; i++) {
            // (an input a variant does not read is not in its program: left out)
            const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(v.gxp, names[i]);
            if (p) {
                a[used] = attributes[i];
                a[used++].regIndex = uint16_t(sceGxmProgramParameterGetResourceIndex(p));
            }
        }
        SceGxmVertexStream stream = {uint16_t(stride), SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
        int err = sceGxmShaderPatcherCreateVertexProgram(patcher_, id, a, used, &stream, 1, &v.program);
        if (err < 0) {
            fprintf(stderr, "[vita gs] sceGxmShaderPatcherCreateVertexProgram: 0x%08x\n", unsigned(err));
            return false;
        }
        static const char *const rows[4] = {"uM0", "uM1", "uM2", "uM3"};
        static const char *const lights[3] = {"uL0", "uL1", "uL2"};
        static const char *const colours[3] = {"uC0", "uC1", "uC2"};
        for (int i = 0; i < 4; i++) {
            v.m[i].find(v.gxp, rows[i]);
        }
        for (int i = 0; i < 3; i++) {
            v.l[i].find(v.gxp, lights[i]);
            v.c[i].find(v.gxp, colours[i]);
        }
        v.amb.find(v.gxp, "uAmb");
        v.tex.find(v.gxp, "uTex");
        v.pp.find(v.gxp, "uPP");
        v.pc.find(v.gxp, "uPC");
        v.wave.find(v.gxp, "uWave");
        v.col.find(v.gxp, "uCol");
        v.cut.find(v.gxp, "uCut");
        v.fogab.find(v.gxp, "uFogAB");
        v.sets.find(v.gxp, "uM");
        v.set_lights.find(v.gxp, "uL");
        v.scale.find(v.gxp, "uScale");
        v.bias.find(v.gxp, "uBias");
        v.sphere.find(v.gxp, "uSph");
        return true;
    }

    bool make_vertex_programs() {
        static const SceGxmVertexAttribute mesh[4] = {{0, 0, SCE_GXM_ATTRIBUTE_FORMAT_S16, 4, 0},
                                                      {0, 8, SCE_GXM_ATTRIBUTE_FORMAT_S16, 4, 0},
                                                      {0, 16, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 0},
                                                      {0, 24, SCE_GXM_ATTRIBUTE_FORMAT_U8, 4, 0}};
        static const char *const mesh_names[4] = {"aPos", "aNrm", "aSt", "aCol"};
        static const SceGxmVertexAttribute prim[3] = {{0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, 0},
                                                      {0, 16, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 0},
                                                      {0, 28, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 0}};
        static const char *const prim_names[3] = {"aPos", "aTex", "aCol"};
        // (each once more for the mirror image, cut at its water: the distance from the water, a row by the place
        // as the matrix's rows are, given to the chip as a clip distance. The other sources stay as they were kept)
        auto cut_source = [](std::string source, const char *row) {
            const std::string tail = "out float4 vTex : TEXCOORD0) {\n";
            size_t at = source.find(tail);
            if (at == std::string::npos) {
                return std::string();
            }
            source.replace(at, tail.size(), std::string("out float4 vTex : TEXCOORD0, out float vCut : CLP0) {\n    vCut = dot(") +
                                                row + ", aPos);\n");
            return source;
        };
        for (int i = 0; i < 5; i++) { // (the fifth: the effects')
            std::string source = std::string("#define PL ") + ((i & 1) ? "1" : "0") + "\n#define WAVE " +
                                 ((i & 2) ? "1" : "0") + "\n#define UCOL " + ((i & 4) ? "1" : "0") + "\n" +
                                 fog_define() + vertex_fog_source + mesh_vertex_source;
            if (!make_vertex_program(mesh_programs_[i], source, mesh, mesh_names, 4, MESH_VERTEX)) {
                return false;
            }
            std::string cut = cut_source("uniform float4 uCut;\n" + source, "uCut");
            if (cut.empty() || !make_vertex_program(mesh_programs_[5 + i], cut, mesh, mesh_names, 4, MESH_VERTEX)) {
                fprintf(stderr, "[vita gs] no vertex program with the mirror image's cut: drawn whole\n");
                cut_ok_ = false;
            }
        }
        // (the skinned models': lit without and with point lights, and the sphere pass)
        static const SceGxmVertexAttribute skin[4] = {{0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, 0},
                                                      {0, 16, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, 0},
                                                      {0, 32, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, 0},
                                                      {0, 48, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, 0}};
        for (int i = 0; i < 3; i++) {
            std::string source = std::string("#define PL ") + (i == 1 ? "1" : "0") + "\n#define SPHERE " +
                                 (i == 2 ? "1" : "0") + "\n" + fog_define() + vertex_fog_source + skin_vertex_source;
            if (!make_vertex_program(skin_programs_[i], source, skin, mesh_names, 4, SKIN_VERTEX)) {
                return false;
            }
            std::string cut = cut_source("uniform float4 uCut[2];\n" + source, "uCut[(int)floor(aCol.w * 0.5 + 0.25)]");
            if (cut.empty() || !make_vertex_program(skin_programs_[3 + i], cut, skin, mesh_names, 4, SKIN_VERTEX)) {
                fprintf(stderr, "[vita gs] no vertex program with the mirror image's cut: drawn whole\n");
                cut_ok_ = false;
            }
        }
        static const SceGxmVertexAttribute menu[4] = {{0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, 0},
                                                      {0, 16, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, 0},
                                                      {0, 32, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 0},
                                                      {0, 40, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 0}};
        // (KF4_VITA_MENU_MODELS=0: by the game's packets)
        menu_models_drawn = !(getenv("KF4_VITA_MENU_MODELS") && atoi(getenv("KF4_VITA_MENU_MODELS")) == 0) &&
                            make_vertex_program(menu_program_, menu_vertex_source, menu, mesh_names, 4, MENU_VERTEX);
        static const SceGxmVertexAttribute effect[3] = {{0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, 0},
                                                        {0, 16, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 0},
                                                        {0, 24, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 0}};
        static const char *const effect_names[3] = {"aPos", "aSt", "aCol"};
        // (KF4_VITA_EFFECTS_TOGETHER=0: each a draw of its own)
        const char *together = getenv("KF4_VITA_EFFECTS_TOGETHER");
        effects_together_ = (!together || atoi(together) != 0) &&
                            make_vertex_program(effect_program_, std::string(fog_define()) + vertex_fog_source + effect_vertex_source,
                                                effect, effect_names, 3, sizeof(EffectVertex));
        return make_vertex_program(prim_program_, std::string(fog_define()) + prim_vertex_source, prim, prim_names, 3, PRIM_VERTEX);
    }

    // A buffer of a screen's size: its pixels, its surface to draw into and its texture to read
    bool make_screen_pixels(Screen &s) {
        const uint32_t rw = SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE;
        s.pixels = static_cast<uint8_t *>(gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 4 * SCREEN_STRIDE * SCREEN_H, rw));
        if (!s.pixels) {
            return false;
        }
        memset(s.pixels, 0, 4 * SCREEN_STRIDE * SCREEN_H);
        checked(sceGxmColorSurfaceInit(&s.surface, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR,
                                       msaa_ != SCE_GXM_MULTISAMPLE_NONE ? SCE_GXM_COLOR_SURFACE_SCALE_MSAA_DOWNSCALE
                                                                         : SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                       SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, SCREEN_W, SCREEN_H, SCREEN_STRIDE, s.pixels),
                "sceGxmColorSurfaceInit");
        checked(sceGxmTextureInitLinear(&s.texture, s.pixels, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, SCREEN_STRIDE, SCREEN_H, 1),
                "sceGxmTextureInitLinear (a screen)");
        return true;
    }

    // A buffer of a screen's size set to be drawn at one of SIZES, in its top left: its surface, its texture (as tall
    // as the picture, so that a read of it as a texture is as of the whole size's) and the frame's place across it
    void resize(Screen &s, int size) {
        if (s.size == size || !s.pixels) {
            return;
        }
        s.size = size;
        s.w = SIZES[size].w;
        s.h = SIZES[size].h;
        checked(sceGxmColorSurfaceInit(&s.surface, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR,
                                       msaa_ != SCE_GXM_MULTISAMPLE_NONE ? SCE_GXM_COLOR_SURFACE_SCALE_MSAA_DOWNSCALE
                                                                         : SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                       SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, s.w, s.h, SCREEN_STRIDE, s.pixels),
                "sceGxmColorSurfaceInit (a size)");
        checked(sceGxmTextureInitLinear(&s.texture, s.pixels, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, SCREEN_STRIDE, s.h, 1),
                "sceGxmTextureInitLinear (a size)");
        s.vw = view_w_ * float(s.w) / float(SCREEN_W);
        s.vx = (float(s.w) - s.vw) / 2.0f;
    }

    // A surface over a screen-sized buffer's pixels with no multisampling (the rest's: rest_target_)
    void flat_surface(SceGxmColorSurface &out, const Screen &s) {
        checked(sceGxmColorSurfaceInit(&out, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                       SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, s.w, s.h, SCREEN_STRIDE, s.pixels),
                "sceGxmColorSurfaceInit (flat)");
    }

    // The size the next frame is drawn at: the display's thread's choice (dynres), the whole size in a dialog
    int frame_size() const {
        static const int fixed = getenv("KF4_VITA_SIZE") ? std::max(0, std::min(atoi(getenv("KF4_VITA_SIZE")), NSIZES - 1)) : -1;
        const int want = fixed >= 0 ? fixed : dynres_want.load(std::memory_order_relaxed);
        if (!whole_size() && (!world_marked_ || !world_[0].pixels)) {
            return 0; // (the world drawn smaller only where the game marks its end: a frame of play)
        }
        return want < sizes_ ? want : sizes_ - 1;
    }
    static bool whole_size() {
        static const bool whole = getenv("KF4_VITA_SIZE_WHOLE") && atoi(getenv("KF4_VITA_SIZE_WHOLE")) != 0;
        return whole;
    }

    static void swap_world(Screen &a, Screen &b) {
        std::swap(a.pixels, b.pixels);
        std::swap(a.surface, b.surface);
        std::swap(a.texture, b.texture);
        std::swap(a.size, b.size);
        std::swap(a.w, b.w);
        std::swap(a.h, b.h);
        std::swap(a.vw, b.vw);
        std::swap(a.vx, b.vx);
    }

    // What the chip was last told (programs, uniforms, texture, depth, stencil): told again by the next draw
    void forget_state() {
        last_vertex_ = nullptr;
        last_fragment_ = nullptr;
        texture_set_ = false;
        last_z_ = 0xFFFFFFFFu;
        last_stencil_ = 0xFF;
        last_stream_ = nullptr;
        fragment_uniforms_ = false;
    }

    // The world drawn at a smaller size (from, in its top left) scaled up over the whole of the scene that is open,
    // which draws into `into` (ms: with multisampling), each pixel the four nearest blended; then
    // what the chip was told is forgotten, so that the draws after it, and the tape, tell it all again
    void composite(const Screen &from, const Screen &into, bool ms, bool mirror = false) {
        Setup s;
        s.draw = true;
        s.variant = F_TME | 1 * F_TFX | F_TCC | F_SURF;
        s.blend = blend_of(SCE_GXM_BLEND_FUNC_NONE, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_COLOR_MASK_ALL);
        FragmentProgram *f = fragment_program(s.variant, s.blend, 0, ms);
        uint8_t *v = static_cast<uint8_t *>(take_prims(6 * PRIM_VERTEX, 16));
        SceGxmTexture *texture = static_cast<SceGxmTexture *>(take_prims(sizeof(SceGxmTexture), 16));
        if (!f || !v || !texture) {
            return;
        }
        // (as wide as the picture, so that the last column's blend is with itself, not what lies past it)
        checked(sceGxmTextureInitLinearStrided(texture, from.pixels, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, from.w, from.h,
                                               SCREEN_STRIDE * 4),
                "sceGxmTextureInitLinearStrided (the world)");
        sceGxmTextureSetMagFilter(texture, SCE_GXM_TEXTURE_FILTER_LINEAR);
        sceGxmTextureSetMinFilter(texture, SCE_GXM_TEXTURE_FILTER_LINEAR);
        sceGxmTextureSetUAddrMode(texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmSetViewport(context_, into.vx + into.vw / 2.0f, into.vw / 2.0f, float(into.h) / 2.0f, -(float(into.h) / 2.0f), 0.5f, 0.5f);
        sceGxmSetVertexProgram(context_, prim_program_.program);
        sceGxmSetFragmentProgram(context_, f->program);
        if (f->shader->uniforms) {
            void *buffer = nullptr;
            checked(sceGxmReserveFragmentDefaultUniformBuffer(context_, &buffer), "sceGxmReserveFragmentDefaultUniformBuffer");
            set(buffer, f->shader->fogcol, 4, s.fogcol);
            set(buffer, f->shader->alpha, 4, s.alpha);
            set(buffer, f->shader->fogab, 4, fog_ab_);
        }
        sceGxmSetFragmentTexture(context_, 0, texture);
        sceGxmSetFrontDepthFunc(context_, SCE_GXM_DEPTH_FUNC_ALWAYS);
        sceGxmSetFrontDepthWriteEnable(context_, SCE_GXM_DEPTH_WRITE_DISABLED);
        sceGxmSetFrontStencilFunc(context_, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP,
                                  SCE_GXM_STENCIL_OP_KEEP, 0xFF, 0xFF);
        const int corner[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
        const float edge = float(into.w) / into.vw; // (the whole buffer: the view is the middle of it)
        for (int i = 0; i < 6; i++) {
            float q[7] = {corner[i][0] ? edge : -edge, corner[i][1] ? -1.0f : 1.0f, 0.0f, 1.0f,
                          (corner[i][0] != 0) != mirror ? 1.0f : 0.0f, corner[i][1] ? 1.0f : 0.0f, 1.0f};
            memcpy(v + i * PRIM_VERTEX, q, sizeof(q));
            memset(v + i * PRIM_VERTEX + 28, 0x80, 4);
        }
        sceGxmSetVertexStream(context_, 0, v);
        checked(sceGxmDraw(context_, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, prim_indices_, 6),
                "sceGxmDraw (the world scaled up)");
        forget_state();
        counts_.world_scaled++;
    }

    // The frame's world is whole (the game's mark, or the frame's end without one): its scene ended, the frame's own
    // buffer drawn into again at the whole size, the world scaled up into it first
    void finish_split() {
        if (!split_open_) {
            return;
        }
        flush_prims();
        if (test_reopen() && open_ == split_slot_) {
            end_scene();
            begin_scene(split_slot_);
        }
        if (tape_live_ && tape_slot_ == split_slot_ && !tape_done_) {
            tape_.push_back(T_SPLIT); // (the picture between does the same there)
        }
        if (open_ >= 0) {
            end_scene();
        }
        const int slot = split_slot_;
        rest_slot_ = slot;
        swap_world(screens_[slot], world_[0]);
        split_open_ = false;
        begin_scene(slot); // (the rest's: rest_slot_)
        static const bool no_scale = getenv("KF4_VITA_SPLIT_NOSCALE") != nullptr; // (a test: the rest's cost alone)
        if (!no_scale) {
            composite(world_[0], screens_[slot], ms_for(slot), split_mirror_);
        }
        split_mirror_ = false;
        sceGxmSetViewport(context_, screens_[slot].vx + screens_[slot].vw / 2.0f, screens_[slot].vw / 2.0f,
                          float(screens_[slot].h) / 2.0f, -(float(screens_[slot].h) / 2.0f), 0.5f, 0.5f);
    }

    // What is drawn so far, left for right (the game's mark, in Sorrow Mode). A world drawn apart (dynamic resolution, or
    // at the whole size for this alone: begin_scene) is turned as it is put into the frame, which costs a copy that a
    // smaller world pays anyway, and the picture between does the same. Anything else (the first such frame, 30 frames a
    // second, the maps) is copied out and drawn back turned.
    void mirror_world() {
        flush_prims();
        mirror_seen_ = true;
        if (split_open_) {
            split_mirror_ = true;
            tape_mirror_ = tape_split_ && tape_slot_ == split_slot_;
            return;
        }
        // (its scene may have been ended by a vblank in the middle of it, or its draws all be kept for later: has_held)
        int slot = open_ >= 0 && open_ < SCREENS ? open_ : frame_slot_;
        for (const Held &h : held_) {
            if (open_ != slot && h.slot < SCREENS) {
                slot = h.slot;
            }
        }
        if (slot < 0 || slot >= SCREENS) {
            return;
        }
        if (!screens_[SNAPSHOT].pixels && (surfaces_failed_ || !make_screen_pixels(screens_[SNAPSHOT]))) {
            surfaces_failed_ = true;
            return;
        }
        resize(screens_[SNAPSHOT], screens_[slot].size);
        copy_surface(slot, SNAPSHOT);
        snapshot_valid_ = false; // (of a frame that is no more)
        begin_scene(slot);
        composite(screens_[SNAPSHOT], screens_[slot], ms_for(slot), true);
        sceGxmSetViewport(context_, screens_[slot].vx + screens_[slot].vw / 2.0f, screens_[slot].vw / 2.0f,
                          float(screens_[slot].h) / 2.0f, -(float(screens_[slot].h) / 2.0f), 0.5f, 0.5f);
        tape_bad_ = true; // (the tape has not got it)
    }

    static bool screen_frame(uint32_t fbp, uint32_t fbw) { return fbw == 10 && (fbp == 0 || fbp == 70 || fbp == 140); }

    // The buffer context c's FRAME names: a screen's, or one of the others the game draws into, made when first
    // drawn into, of the size its scissor then says (the scrolling textures' 128 x 128, the reflection's 256 x 256:
    // each a render target of that size with a depth buffer of its own; one of a frame's width: a screen's size,
    // with the frames' depth). -1: none
    int surface_of(const GsRegisterFile &r, uint32_t c) {
        uint64_t frame = r.reg[gs_reg::frame_1 + c], sc = r.reg[gs_reg::scissor_1 + c];
        uint32_t fbp = bits(frame, 0, 9), fbw = bits(frame, 16, 6);
        if (screen_frame(fbp, fbw)) {
            return screen_of(fbp, true);
        }
        uint32_t psm = bits(frame, 24, 6);
        return other_surface(fbp, fbw, psm == 0x02 || psm == 0x0A ? 2 : 4, std::min(bits(sc, 16, 11) + 1, fbw * 64),
                             bits(sc, 48, 11) + 1);
    }

    int other_surface(uint32_t fbp, uint32_t fbw, uint32_t bytes, uint32_t gw, uint32_t gh) {
        int free_slot = -1;
        // The blocks of the GS's memory the game draws there: the scissor's rows, not the buffer's own (a screen's
        // size for any wider than 256). The menus grab the frame into 224 rows at block 0x3240 and keep their
        // textures from 0x3B40 on, where a frame of 448 rows would be: each upload of one took the grab for written
        // over, and the menus' backdrop was read from the uploads' memory, black.
        const uint32_t blocks = std::min((fbw * 64 * std::min(gh, 448u) * bytes + 255) / 256, 0x4000u - std::min(fbp * 32, 0x4000u));
        for (int i = SCREENS; i < SNAPSHOT; i++) {
            if (screens_[i].pixels && screens_[i].fbp == fbp && screens_[i].fbw == fbw && screens_[i].current) {
                screens_[i].blocks = std::max(screens_[i].blocks, blocks);
                return i;
            }
            if (!screens_[i].pixels && free_slot < 0) {
                free_slot = i;
            }
        }
        if (free_slot < 0 || surfaces_failed_ || gw < 16 || gh < 16 || gw > 640 || gh > 512 || fbw == 0) {
            return -1;
        }
        Screen &s = screens_[free_slot];
        if (gw > 256) {
            if (!make_screen_pixels(s)) {
                surfaces_failed_ = true;
                return -1;
            }
            s.gw = GS_W;
            s.gh = GS_H;
        } else {
            if (!make_small(s, (gw + 31u) & ~31u, (gh + 31u) & ~31u, nullptr)) {
                surfaces_failed_ = true;
                return -1;
            }
        }
        s.fbp = fbp;
        s.fbw = fbw;
        s.blocks = blocks;
        fprintf(stderr, "[vita gs] a buffer the game draws into: FBP %u (blocks 0x%x to 0x%x), %u wide, %.0fx%.0f, %u bytes a pixel\n",
                fbp, fbp * 32, fbp * 32 + blocks, fbw * 64, s.gw, s.gh, bytes);
        return free_slot;
    }

    // A small buffer's memory: its pixels, its depth and (unless given: one of the same size) its render target
    bool make_small(Screen &s, uint32_t w, uint32_t h, SceGxmRenderTarget *shared) {
        const uint32_t rw = SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE;
        s.pixels = static_cast<uint8_t *>(gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 4 * w * h, rw));
        void *depth = gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 4 * w * h, rw);
        void *stencil = gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, w * h, rw);
        SceGxmRenderTargetParams tp;
        memset(&tp, 0, sizeof(tp));
        tp.width = uint16_t(w);
        tp.height = uint16_t(h);
        tp.scenesPerFrame = 1;
        tp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
        tp.driverMemBlock = -1;
        int err = -1;
        s.target = shared;
        if (!s.pixels || !depth || !stencil || (!shared && (err = sceGxmCreateRenderTarget(&tp, &s.target)) < 0)) {
            fprintf(stderr, "[vita gs] no buffer of %ux%u for the game to draw into (0x%08x)\n", w, h, unsigned(err));
            s.pixels = nullptr;
            s.target = nullptr;
            return false;
        }
        memset(s.pixels, 0, 4 * w * h);
        memset(stencil, 0, w * h);
        s.depth = new SceGxmDepthStencilSurface;
        checked(sceGxmColorSurfaceInit(&s.surface, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR,
                                       SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, w, h, w, s.pixels),
                "sceGxmColorSurfaceInit (a buffer)");
        checked(sceGxmDepthStencilSurfaceInit(s.depth, SCE_GXM_DEPTH_STENCIL_FORMAT_DF32_S8,
                                              SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, w, depth, stencil),
                "sceGxmDepthStencilSurfaceInit (a buffer)");
        sceGxmDepthStencilSurfaceSetForceStoreMode(s.depth, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
        sceGxmDepthStencilSurfaceSetBackgroundDepth(s.depth, 0.0f);
        checked(sceGxmTextureInitLinear(&s.texture, s.pixels, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, w, h, 1),
                "sceGxmTextureInitLinear (a buffer)");
        s.w = s.stride = w;
        s.h = h;
        s.gw = float(w);
        s.gh = float(h);
        s.vx = 0.0f;
        s.vw = float(w);
        return true;
    }

    // A small buffer the game draws twice in a frame, with draws of the frame that read it between. Map 25 makes its flowing
    // lava's texture before the world is drawn, and before its late records draws one flat colour over the same memory
    // (two maps loaded at once, each with a moving texture of the late records', share one too). The second draw is kept
    // for the end of the frame's scene, so the frame was right; but the picture between is drawn after it, and had the river
    // flat orange in every other picture. So contents drawn over all of what this frame has read go into a buffer of
    // their own, and each draw reads the one that was there when the game drew it. They are counted from each
    // frame's start: a map's second is the same buffer every frame, and what is drawn late reads what it held the frame
    // before, as with one. KF4_VITA_REDRAWN=0: one buffer, as it was.
    void redrawn(const GsRegisterFile &r, uint32_t c, const GifPrimitive &p) {
        static const bool on = !getenv("KF4_VITA_REDRAWN") || atoi(getenv("KF4_VITA_REDRAWN")) != 0;
        const uint64_t frame = r.reg[gs_reg::frame_1 + c];
        const uint32_t fbp = bits(frame, 0, 9), fbw = bits(frame, 16, 6);
        // (only the moving textures, 128 wide, not the reflection; and where the frames' ends are marked: play)
        if (!on || fbw > 2 || vblanks_ - whole_at_ > 8) {
            return;
        }
        int at = -1;
        for (int i = SCREENS; i < SNAPSHOT && at < 0; i++) {
            at = small_target(i) && screens_[i].current && screens_[i].fbp == fbp && screens_[i].fbw == fbw ? i : -1;
        }
        if (at < 0) {
            return;
        }
        Screen &was = screens_[at];
        const bool first = was.frame != game_frame_; // (the frame's first draw into it)
        if (!first && !was.frame_read) {
            return;
        }
        const int version = first ? 0 : was.version + 1;
        int to = version == was.version ? at : drawn_over(r, c, p, was) ? version_of(at, version) : -1;
        if (to < 0) { // (drawn on what is there: that buffer still)
            to = at;
            was.stale = false;
        } else {
            screens_[to].stale = version > 0 && screens_[to].frame + 1 != game_frame_;
            screens_[to].frame_read = false;
        }
        was.current = false;
        screens_[to].current = true;
        screens_[to].frame = game_frame_;
    }

    // A primitive that leaves nothing of what buffer sc held: a sprite over all of it, of its own colour alone
    static bool drawn_over(const GsRegisterFile &r, uint32_t c, const GifPrimitive &p, const Screen &sc) {
        const uint64_t alpha = r.reg[gs_reg::alpha_1 + c], test = r.reg[gs_reg::test_1 + c], off = r.reg[gs_reg::xyoffset_1 + c];
        const bool blended = bits(p.prim, 6, 1) && !(bits(alpha, 0, 2) == bits(alpha, 2, 2) && bits(alpha, 6, 2) == 0);
        const uint32_t atst = bits(test, 1, 3);
        const bool all = !bits(test, 0, 1) || atst == 1 || (atst == 0 && bits(test, 12, 2) == 1); // (never, but the frame written)
        if (p.shape != PrimitiveShape::sprite || blended || !all || bits(r.reg[gs_reg::frame_1 + c], 32, 32) != 0) {
            return false;
        }
        const float ox = float(bits(off, 0, 16)), oy = float(bits(off, 32, 16));
        const float x0 = (float(p.vertices[0].x) - ox) / 16.0f, y0 = (float(p.vertices[0].y) - oy) / 16.0f;
        const float x1 = (float(p.vertices[1].x) - ox) / 16.0f, y1 = (float(p.vertices[1].y) - oy) / 16.0f;
        return std::min(x0, x1) <= 0.0f && std::min(y0, y1) <= 0.0f && std::max(x0, x1) >= sc.gw - 1.0f && std::max(y0, y1) >= sc.gh - 1.0f;
    }

    // The buffer for the contents numbered `version` of small buffer `slot`'s memory, made when first asked for. -1: none
    int version_of(int slot, int version) {
        const Screen &of = screens_[slot];
        int room = -1;
        for (int i = SCREENS; i < SNAPSHOT; i++) {
            const Screen &s = screens_[i];
            if (small_target(i) && s.fbp == of.fbp && s.fbw == of.fbw && s.version == version) {
                return i;
            }
            if (!s.pixels && room < 0) {
                room = i;
            }
        }
        if (room < 0 || versions_ >= VERSIONS_MOST || version > 2) {
            return -1;
        }
        Screen &s = screens_[room];
        if (!make_small(s, of.w, of.h, of.target)) {
            versions_ = VERSIONS_MOST;
            return -1;
        }
        versions_++;
        s.fbp = of.fbp;
        s.fbw = of.fbw;
        s.blocks = of.blocks;
        s.version = version;
        s.current = false;
        fprintf(stderr, "[vita gs] vblank %llu: FBP %u is drawn again in a frame that has read it: a buffer of its own for that\n",
                (unsigned long long)vblanks_, s.fbp);
        return room;
    }

    // The buffer a texture at tbp, tbw wide, is read from, when the game drew what the GS's memory holds there;
    // rows: how far down it the texture starts. -1: the memory is uploads'
    int source_surface(uint32_t tbp, uint32_t tbw, uint32_t &rows) const {
        int best = -1;
        for (int i = 0; i < SNAPSHOT; i++) {
            const Screen &s = screens_[i];
            if (!s.pixels || !s.live || s.fbp == 0xFFFFFFFFu || s.fbw != tbw || tbp < s.fbp * 32 || tbp >= s.fbp * 32 + s.blocks ||
                (tbp - s.fbp * 32) % (tbw * 32) != 0) {
                continue;
            }
            if (best < 0 || s.used > screens_[best].used) {
                best = i;
                rows = (tbp - s.fbp * 32) / (tbw * 32) * 32;
            }
        }
        return best;
    }

    // A buffer the game drew into, as the texture TEX0 and its registers read it
    const Bound *surface_bind(int slot, const GsRegisterFile &r, uint32_t c, uint32_t rows) {
        Screen &sc = screens_[slot];
        uint64_t tex0 = r.reg[gs_reg::tex0_1 + c], tex1 = r.reg[gs_reg::tex1_1 + c], clamp = r.reg[gs_reg::clamp_1 + c];
        uint32_t tw = 1u << std::min(bits(tex0, 26, 4), 10u), th = 1u << std::min(bits(tex0, 30, 4), 10u);
        uint32_t wms = bits(clamp, 0, 2), wmt = bits(clamp, 2, 2);
        uint64_t key = mix(mix(uint64_t(slot) | uint64_t(rows) << 8 | uint64_t(tw) << 24 | uint64_t(th) << 40, tex1 & 0x1E0),
                           uint64_t(wms | wmt << 2) | uint64_t(uint32_t(sc.gh)) << 8 | uint64_t(sc.size) << 40);
        // (and the memory it has now: begin_scene and swap_world give a buffer another's. Without this the credits after
        // the ending, whose pictures go through a buffer the game showed a moment before, were black in most runs)
        key = mix(key, uint64_t(uintptr_t(sc.pixels)));
        Bound &b = surface_bound_[key];
        sc.reads++;
        if (b.ok) {
            return &b;
        }
        b.texture = sc.texture;
        bool mag = bits(tex1, 5, 1) != 0;
        uint32_t mmin = bits(tex1, 6, 3);
        bool min = mmin == 1 || mmin >= 4;
        sceGxmTextureSetMagFilter(&b.texture, mag ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetMinFilter(&b.texture, min ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
        // (repeated only when the texture is the whole of a buffer of its own size)
        bool whole = sc.target && float(tw) == sc.gw && float(th) == sc.gh && rows == 0 && sc.w == tw && sc.h == th;
        sceGxmTextureSetUAddrMode(&b.texture, (wms == 0 || wms == 3) && whole ? SCE_GXM_TEXTURE_ADDR_REPEAT
                                                                             : SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(&b.texture, (wmt == 0 || wmt == 3) && whole ? SCE_GXM_TEXTURE_ADDR_REPEAT
                                                                             : SCE_GXM_TEXTURE_ADDR_CLAMP);
        b.ux = sc.vw / sc.gw / float(sc.stride);
        b.uy = 1.0f / sc.gh;
        b.ox = sc.vx / float(sc.stride);
        b.oy = float(rows) * b.uy;
        b.sx = float(tw) * b.ux;
        b.sy = float(th) * b.uy;
        b.w = float(sc.stride);
        b.h = float(sc.h);
        b.nearest = !mag && !min;
        b.ok = true;
        return &b;
    }

    // An upload into a frame's memory, PSMCT32 and as wide as the frame: a picture shown as it is (a loading
    // screen's), or read back as a texture (the fade from the title to it reads it at 1024 by 1024, which as a
    // texture kept was 4 MB a frame). Its pixels are drawn over the frame's buffer, which stays what the GS's memory
    // holds there, so both are the buffer's own. The pixels wait in a memory of their own for the scene to be drawn;
    // when that is full, the scenes that read it are waited for.
    bool frame_upload(int slot, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::span<const uint8_t> bytes) {
        Screen &sc = screens_[slot];
        const uint32_t stride = (w + 7u) & ~7u, size = stride * h * 4;
        const bool whole = x == 0 && y == 0 && float(w) >= sc.gw;
        if (!pictures_.base || size > pictures_.size || bytes.size() < size_t(w) * h * 4 || w == 0 || h == 0 ||
            (!whole && (!sc.live || float(y + h) > sc.gh))) {
            if (log_targets_) {
                note_once(mix(0xF4A3E, uint64_t(slot) << 32 | size), "a picture into a frame not taken: %ux%u at %u,%u, %u bytes given, "
                          "the frame %.0fx%.0f%s, the pictures' memory %u bytes", w, h, x, y, unsigned(bytes.size()), sc.gw, sc.gh,
                          sc.live ? "" : " (not what the GS's memory holds)", pictures_.size);
            }
            return false;
        }
        flush_prims();
        if (slot == tape_slot_) {
            tape_bad_ = true; // (pixels put into the frame: not a draw the tape has)
        }
        uint8_t *data = static_cast<uint8_t *>(pictures_.take(size, 16));
        if (!data) {
            if (open_ >= 0) {
                end_scene();
            }
            sceGxmFinish(context_);
            pictures_.used = 0;
            data = static_cast<uint8_t *>(pictures_.take(size, 16));
        }
        for (uint32_t row = 0; row < h; row++) {
            memcpy(data + size_t(row) * stride * 4, bytes.data() + size_t(row) * w * 4, size_t(w) * 4);
        }
        Bound b;
        if (sceGxmTextureInitLinear(&b.texture, data, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, stride, h, 1) < 0) {
            return false;
        }
        sceGxmTextureSetMagFilter(&b.texture, SCE_GXM_TEXTURE_FILTER_LINEAR);
        sceGxmTextureSetMinFilter(&b.texture, SCE_GXM_TEXTURE_FILTER_LINEAR);
        sceGxmTextureSetUAddrMode(&b.texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(&b.texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
        if (open_ != slot) {
            if (open_ >= 0) {
                end_scene();
            }
            begin_scene(slot);
        }
        if (whole && float(h) > sc.gh) { // (a whole picture taller than the fields drawn there till now)
            sc.gh = float(h);
            sc.blocks = h * 640 * 4 / 256;
        }
        sc.live = true;
        sc.used = ++clock_;
        Setup s;
        s.draw = true;
        s.screen = slot;
        s.variant = F_TME | 1 * F_TFX | F_TCC;
        s.blend = blend_of(SCE_GXM_BLEND_FUNC_NONE, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_COLOR_MASK_ALL);
        s.texture = &b;
        uint8_t *v = static_cast<uint8_t *>(take_prims(6 * PRIM_VERTEX, 16));
        bool drawn = false;
        if (v && apply(s, prim_program_, 0)) {
            const int corner[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
            const float x0 = float(x) / sc.gw * 2.0f - 1.0f, x1 = float(x + w) / sc.gw * 2.0f - 1.0f;
            const float y0 = 1.0f - float(y) / sc.gh * 2.0f, y1 = 1.0f - float(y + h) / sc.gh * 2.0f;
            for (int i = 0; i < 6; i++) {
                float q[7] = {corner[i][0] ? x1 : x0, corner[i][1] ? y1 : y0, 0.0f, 1.0f,
                              corner[i][0] ? float(w) / float(stride) : 0.0f, corner[i][1] ? 1.0f : 0.0f, 1.0f};
                memcpy(v + i * PRIM_VERTEX, q, sizeof(q));
                memset(v + i * PRIM_VERTEX + 28, 0x80, 4);
            }
            stream(v);
            checked(draw_call(prim_indices_, 6),
                    "sceGxmDraw (a picture into a frame)");
            drawn = true;
        }
        texture_set_ = false; // (b is gone)
        last_fragment_ = nullptr;
        fragment_uniforms_ = false;
        counts_.frame_pictures += drawn;
        if (!drawn && log_targets_) {
            note_once(0xF4A3F, "a picture into a frame not drawn: %s", v ? "its draw's state not applied" : "no memory for its vertices");
        }
        return drawn;
    }

    // A replacement movie's picture (port/platform/vita_movie.c, the system's movie player's: YUV 4:2:0, made colours
    // by the texture unit) over the whole of the buffer that goes on the screen: drawn when the picture is another,
    // or something drew into that buffer. Its shape is kept
    // (within 2% of the screen's it fills it: 960 by 540 on 960 by 544), black beyond it. Once the movie is over, the
    // GPU is waited for before its pictures' memory may go.
    void movie_over(int slot) {
        PortVitaMovieFrame f;
        if (slot < 0 || slot >= SCREENS || !port_vita_movie_frame(&f)) {
            if (port_vita_movie_in_gpu()) {
                sceGxmFinish(context_); // (its last draw was in a scene ended at an earlier vblank)
                port_vita_movie_released();
            }
            movie_number_ = ~0u;
            return;
        }
        Screen &sc = screens_[slot];
        if (open_ != slot && !sc.drawn && f.number == movie_number_ && slot == movie_slot_) {
            return; // (what is on the screen is that picture already)
        }
        movie_number_ = f.number;
        movie_slot_ = slot;
        port_vita_flips++; // (drawn into the buffer on the screen, with no change of buffer for the freeze watch to see)
        Bound b;
        // (the player's U and V come in that order, which is GXM's "YVU"; CSC1 is BT.709, as HD encodes are: within 0.2 of
        // 255 of ffmpeg's BT.709 colours, on the screen)
        if (sceGxmTextureInitLinear(&b.texture, f.pixels, SCE_GXM_TEXTURE_FORMAT_YVU420P2_CSC1, f.pitch, f.rows, 0) < 0) {
            return;
        }
        sceGxmTextureSetMagFilter(&b.texture, SCE_GXM_TEXTURE_FILTER_LINEAR);
        sceGxmTextureSetMinFilter(&b.texture, SCE_GXM_TEXTURE_FILTER_LINEAR);
        flush_prims();
        if (open_ != slot) {
            if (open_ >= 0) {
                end_scene();
            }
            begin_scene(slot);
        }
        // (its shape kept, within 2% of the screen's filling it: 960 by 540 on 960 by 544; black beside or above it,
        // drawn here: the texture unit gives a YUV picture's edge, not black, past it)
        const float W = float(SCREEN_W), H = float(SCREEN_H);
        float dw = W, dh = H;
        if (f.shape > W / H * 1.02f) {
            dh = W / f.shape;
        } else if (f.shape < W / H / 1.02f) {
            dw = H * f.shape;
        }
        const int corner[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
        {
            const float fx = float(screens_[slot].w) / W, fy = float(screens_[slot].h) / H; // (a frame of a smaller size)
            sceGxmSetViewport(context_, W * fx / 2.0f, W * fx / 2.0f, H * fy / 2.0f, -H * fy / 2.0f, 0.5f, 0.5f); // (the whole screen)
        }
        bool drawn = false;
        Setup s;
        s.draw = true;
        s.screen = slot;
        s.blend = blend_of(SCE_GXM_BLEND_FUNC_NONE, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_COLOR_MASK_ALL);
        if (dw < W || dh < H) {
            uint8_t *v = static_cast<uint8_t *>(take_prims(6 * PRIM_VERTEX, 16));
            if (v && apply(s, prim_program_, 0)) {
                for (int i = 0; i < 6; i++) {
                    float q[7] = {corner[i][0] ? 1.0f : -1.0f, corner[i][1] ? -1.0f : 1.0f, 0.0f, 1.0f, 0, 0, 1};
                    memcpy(v + i * PRIM_VERTEX, q, sizeof(q));
                    const uint8_t black[4] = {0, 0, 0, 255};
                    memcpy(v + i * PRIM_VERTEX + 28, black, 4);
                }
                stream(v);
                checked(draw_call(prim_indices_, 6), "sceGxmDraw (black beside a replacement movie's picture)");
            }
        }
        s.variant = F_TME | 1 * F_TFX | F_TCC;
        s.texture = &b;
        uint8_t *v = static_cast<uint8_t *>(take_prims(6 * PRIM_VERTEX, 16));
        if (v && apply(s, prim_program_, 0)) {
            const float x = dw / W, y = dh / H, u = float(f.width) / float(f.pitch), t = float(f.height) / float(f.rows);
            for (int i = 0; i < 6; i++) {
                float q[7] = {corner[i][0] ? x : -x, corner[i][1] ? -y : y, 0.0f, 1.0f, corner[i][0] ? u : 0.0f,
                              corner[i][1] ? t : 0.0f, 1.0f};
                memcpy(v + i * PRIM_VERTEX, q, sizeof(q));
                memset(v + i * PRIM_VERTEX + 28, 0x80, 4);
            }
            stream(v);
            checked(draw_call(prim_indices_, 6), "sceGxmDraw (a replacement movie's picture)");
            drawn = true;
        }
        sceGxmSetViewport(context_, sc.vx + sc.vw / 2.0f, sc.vw / 2.0f, float(sc.h) / 2.0f, -(float(sc.h) / 2.0f), 0.5f, 0.5f);
        if (drawn) {
            port_vita_movie_drawn();
            counts_.movie_pictures++;
            movie_in_scene_ = true;
        }
        texture_set_ = false; // (b is gone)
        last_fragment_ = nullptr;
        fragment_uniforms_ = false;
        if (slot == tape_slot_) {
            tape_bad_ = true; // (not a draw of the game's: not one to draw again between frames)
        }
    }

    // One buffer's pixels drawn over the whole of another of the same size (a frame's copy: GsDraw_CopyFrame's,
    // and the one a draw reads when its texture is the frame it is drawn into). Ends the scene.
    void copy_surface(int from, int to) {
        if (open_ != from && has_held(from)) { // (what is kept for the source is part of it)
            if (open_ >= 0) {
                end_scene();
            }
            begin_scene(from);
        }
        if (open_ >= 0) {
            end_scene();
        }
        begin_scene(to);
        Setup s;
        s.draw = true;
        s.screen = to;
        s.variant = F_TME | 1 * F_TFX | F_TCC | F_SURF;
        s.blend = blend_of(SCE_GXM_BLEND_FUNC_NONE, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_COLOR_MASK_ALL);
        Bound b;
        const Screen &f = screens_[from], &t = screens_[to];
        b.texture = f.texture;
        sceGxmTextureSetMagFilter(&b.texture, SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetMinFilter(&b.texture, SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetUAddrMode(&b.texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(&b.texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
        s.texture = &b;
        uint8_t *v = static_cast<uint8_t *>(take_prims(6 * PRIM_VERTEX, 16));
        if (v && apply(s, prim_program_, 0)) {
            const int corner[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
            const float edge = float(t.w) / t.vw; // (the whole buffer: the view is the middle of it)
            for (int i = 0; i < 6; i++) {
                float q[7] = {corner[i][0] ? edge : -edge, corner[i][1] ? -1.0f : 1.0f, 0.0f, 1.0f,
                              corner[i][0] ? float(f.w) / float(f.stride) : 0.0f, corner[i][1] ? 1.0f : 0.0f, 1.0f};
                memcpy(v + i * PRIM_VERTEX, q, sizeof(q));
                memset(v + i * PRIM_VERTEX + 28, 0x80, 4);
            }
            stream(v);
            checked(draw_call(prim_indices_, 6),
                    "sceGxmDraw (a buffer's copy)");
        }
        texture_set_ = false; // (b is gone)
        end_scene();
        counts_.surface_copies++;
    }

    // An upload or a copy over blocks lo to hi of the GS's memory: the buffers drawn there no longer hold it
    void written_over(uint32_t lo, uint32_t hi) {
        for (int i = 0; i < SNAPSHOT; i++) {
            Screen &s = screens_[i];
            if (s.live && s.fbp != 0xFFFFFFFFu && hi >= s.fbp * 32 && lo < s.fbp * 32 + s.blocks) {
                s.live = false;
            }
        }
    }

    FragmentShader *fragment_shader(uint32_t variant) {
        auto it = fragment_shaders_.find(variant);
        if (it != fragment_shaders_.end()) {
            return it->second.failed ? nullptr : &it->second;
        }
        FragmentShader &s = fragment_shaders_[variant];
        char defines[300];
        snprintf(defines, sizeof(defines), "#define TME %u\n#define TFX %u\n#define TCC %u\n#define AT %u\n#define FOG %u\n"
                                           "#define AFIX %u\n",
                 variant & 1, (variant >> 1) & 3, (variant >> 3) & 1, (variant >> 4) & 1, (variant >> 5) & 3,
                 (variant >> 7) & 1);
        if (variant & F_SURF) { // (the others' sources stay as they were compiled and kept)
            strcat(defines, "#define SURF 1\n");
        }
        // (KF4_VITA_HALF=0, a test: the sums in 32-bit floats, as before 2026-12-15)
        static const bool half = !getenv("KF4_VITA_HALF") || atoi(getenv("KF4_VITA_HALF")) != 0;
        if (!half) {
            strcat(defines, "#define half float\n#define half4 float4\n");
        }
        strcat(defines, fog_define());
        s.gxp = compile(std::string(defines) + fragment_source, SHARK_FRAGMENT_SHADER);
        if (!s.gxp || sceGxmShaderPatcherRegisterProgram(patcher_, s.gxp, &s.id) < 0) {
            s.failed = true;
            return nullptr;
        }
        s.fogcol.find(s.gxp, "uFogCol");
        s.alpha.find(s.gxp, "uAlpha");
        s.fogab.find(s.gxp, "uFogAB");
        s.uniforms = sceGxmProgramGetDefaultUniformBufferSize(s.gxp) > 0;
        return &s;
    }

    // blend: SceGxmBlendInfo's fields packed (blend_of); which: 0 the primitives' vertex program, 1 the meshes'
    FragmentProgram *fragment_program(uint32_t variant, uint32_t blend, uint32_t which, bool ms) {
        uint64_t key = uint64_t(variant) | uint64_t(blend) << 16 | uint64_t(which) << 48 | uint64_t(ms) << 56;
        if (FragmentProgram *recent = programs_recent_.find(key)) {
            return recent->program ? recent : nullptr;
        }
        auto it = fragment_programs_.find(key);
        if (it != fragment_programs_.end()) {
            programs_recent_.put(key, &it->second);
            return it->second.program ? &it->second : nullptr;
        }
        FragmentProgram &p = fragment_programs_[key];
        p.shader = fragment_shader(variant);
        if (!p.shader) {
            return nullptr;
        }
        SceGxmBlendInfo info;
        info.colorMask = uint8_t(blend & 0xF);
        info.colorFunc = (blend >> 4) & 0xF;
        info.alphaFunc = info.colorFunc ? SCE_GXM_BLEND_FUNC_ADD : SCE_GXM_BLEND_FUNC_NONE;
        info.colorSrc = (blend >> 8) & 0xF;
        info.colorDst = (blend >> 12) & 0xF;
        info.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE;
        info.alphaDst = SCE_GXM_BLEND_FACTOR_ZERO;
        const SceGxmProgram *vertex = which ? mesh_programs_[0].gxp : prim_program_.gxp;
        int err = sceGxmShaderPatcherCreateFragmentProgram(patcher_, p.shader->id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
                                                           ms ? msaa_ : SCE_GXM_MULTISAMPLE_NONE, &info, vertex, &p.program);
        if (err < 0) {
            fprintf(stderr, "[vita gs] sceGxmShaderPatcherCreateFragmentProgram (variant 0x%x, blend 0x%x): 0x%08x\n",
                    variant, blend, unsigned(err));
            p.program = nullptr;
            return nullptr;
        }
        return &p;
    }

    // ---- The frames -----------------------------------------------------------------------------------
    // The screen buffer a frame buffer of the GS's is drawn in: those a vblank has shown (assign: this one too)
    int screen_of(uint32_t fbp, bool assign) {
        for (int i = 0; i < SCREENS; i++) {
            if (screens_[i].fbp == fbp) {
                return i;
            }
        }
        if (!assign) {
            return -1;
        }
        int best = -1;
        for (int i = 0; i < SCREENS; i++) {
            if (i != shown_ && i != open_ && (best < 0 || screens_[i].used < screens_[best].used)) {
                best = i;
            }
        }
        screens_[best].fbp = fbp;
        screens_[best].used = ++clock_;
        return best;
    }

    // The game writes which buffer is shown right after a vblank, then draws into the one that has left the screen. The
    // vblank's list of the registers (vsync) has that a vblank later, so a frame begun in the buffer on the screen asks
    // for it as it stands now, and puts the other on the screen first. Without this the draw was a vblank early. For a
    // frame of one scene the chip's sync object hid it; one of more (the buffers the game draws into in the middle of a
    // frame: fire, water, scrolled textures) had its first scene drawn over the picture shown.
    // While pictures between are made the screen's order is theirs (between_vsync) and nothing is shown here: leaving_ says
    // that the buffer is about to leave the screen, and the frame goes into the spare. (KF4_VITA_FLIP_EARLY=0: without.)
    void show_swapped(int slot) {
        static const bool early = !getenv("KF4_VITA_FLIP_EARLY") || atoi(getenv("KF4_VITA_FLIP_EARLY")) != 0;
        leaving_ = false;
        if (!early || slot != shown_ || open_ >= 0) {
            return;
        }
        uint64_t pmode = 0, dispfb[2] = {0, 0};
        if (!port_gs_shown_now(&pmode, dispfb) || !(pmode & 3)) {
            return;
        }
        const int now = screen_of(uint32_t(dispfb[(pmode & 2) ? 1 : 0] & 0x1FF), false);
        if (now < 0 || now == shown_ || has_held(now)) {
            return;
        }
        if (between_on_ && (tape_live_ || between_active() || between_ready_ >= 0)) {
            leaving_ = true;
            return;
        }
        hud_frames_ += hud_;
        show(screens_[now]);
        shown_ = now;
        counts_.shown++;
        counts_.shown_early++;
        rec_early_ = true;
    }

    // Tests of what a run meets once in an hour: KF4_VITA_TEST_REOPEN=N, after N frames each frame's world is left and gone
    // back to, as when a vblank falls in the middle of it, its own buffer taken to be on the screen;
    // KF4_VITA_TEST_SCENE_FAIL=N, one scene in N is refused by the chip's library
    static uint64_t test_of(const char *name) { return getenv(name) ? strtoull(getenv(name), nullptr, 0) : 0; }
    bool test_reopen() const {
        static const uint64_t from = test_of("KF4_VITA_TEST_REOPEN");
        return from && counts_.shown > from;
    }
    bool test_scene_fail() const {
        static const uint64_t each = test_of("KF4_VITA_TEST_SCENE_FAIL");
        return each && counts_.shown > 200 && uint64_t(scene_serial_) % each == 0;
    }

    void begin_scene(int slot) {
        if (split_open_ && slot < SCREENS && slot != split_slot_ && !screens_[slot].drawn) {
            finish_split(); // (a frame begun in another buffer with the last one's world never marked whole)
            if (open_ >= 0) {
                end_scene();
            }
        }
        if (slot < SCREENS) {
            show_swapped(slot);
            frame_slot_ = slot;
        }
        Stage stage(ST_SCENE);
        Screen &sc = screens_[slot];
        // (a screen's scene takes the next of the primitives' memories; another buffer's goes on in the one in use,
        // after what is there, while that is under half full)
        if (slot < SCREENS || prims_[prim_arena_].used > prims_[prim_arena_].size / 2) {
            prim_arena_ = int(++arena_serial_ % uint64_t(prim_arenas_));
            if (notify_[prim_arena_] != notify_want_[prim_arena_]) {
                const uint64_t from = now_us();
                SceGxmNotification n = {&notify_[prim_arena_], notify_want_[prim_arena_]};
                sceGxmNotificationWait(&n); // (the scene that last read this memory is still being drawn)
                counts_.us_arena_waits += now_us() - from;
                screen_waited(now_us() - from);
            }
            if (between_reads_[prim_arena_]) {
                // (and so may be the last picture between whose tape read it: the chip writes the pictures' numbers
                // in turn, so that one or a later)
                const uint64_t from = now_us();
                bool waited = false;
                while (int32_t(notify_[BETWEEN_NOTIFY] - between_read_serial_[prim_arena_]) < 0 && now_us() - from < 100000) {
                    sceKernelDelayThread(100);
                    waited = true;
                }
                counts_.between_arena_waits += waited;
                screen_waited(now_us() - from);
                between_reads_[prim_arena_] = false;
            }
            arena_gen_[prim_arena_]++;
            prims_[prim_arena_].used = 0;
            if (!prims_more_[prim_arena_].empty()) {
                prims_[prim_arena_].base = prims_base_[prim_arena_];
                if (prims_at_[prim_arena_] == 0) {
                    for (uint8_t *block : prims_more_[prim_arena_]) { // (the chip is done with them: waited for above)
                        sceGxmUnmapMemory(block);
                        sceKernelFreeMemBlock(sceKernelFindMemBlockByAddr(block, 0));
                    }
                    prims_more_[prim_arena_].clear();
                    fprintf(stderr, "[vita gs] primitives' memory %d: as it was\n", prim_arena_);
                }
                prims_at_[prim_arena_] = 0;
            }
        }
        if (sc.depth) {
            // (its depth starts at 0, the farthest, each frame: the GS's is in the frames' depth buffer, which the game
            // cleared)
            sceGxmDepthStencilSurfaceSetForceLoadMode(sc.depth, sc.depth_kept ? SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED
                                                                              : SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
            reopened_ = sc.depth_kept;
            sc.depth_kept = true;
        }
        vis_begin(slot);
        // (with pictures between: the comment at on_screen) a frame begun in a buffer that is leaving the screen goes
        // into the spare, which that buffer then is
        bool moved_in = false;
        // (not a frame whose world is being drawn small, gone back to after a vblank in the middle of it: what it has then
        // is the small world's buffer, and the spare would keep that one's size. A later frame had the spare as its own,
        // and its scene at the whole size was refused, 0x805b0003: the freeze of 2026-12-19. It moves as its rest begins.)
        const bool half = split_open_ && slot == split_slot_;
        const bool in_use = on_screen[sc.phys].load() > 0 || test_reopen();
        Screen *spare = nullptr;
        if (between_on_ && slot < SCREENS && !half && (on_display_phys_ != sc.phys || leaving_) && in_use) {
            // (while no pictures between are made theirs are spares as well: without them a screen one frame behind had
            // all three of the game's in use, and the frame waited for up to two vblanks in every other one: Frame Rate
            // 30 ran at 80% of its speed over the walk. KF4_VITA_LEND=0: only the one)
            static const bool lend = !getenv("KF4_VITA_LEND") || atoi(getenv("KF4_VITA_LEND")) != 0;
            if (on_screen[spare_.phys].load() == 0) {
                spare = &spare_;
            }
            for (int i = 0; i < 2 && !spare && lend && !between_making(); i++) {
                if (between_ready_ != i && on_screen[between_[i].phys].load() == 0) {
                    spare = &between_[i];
                    counts_.between_lent++;
                }
            }
        }
        if (spare) {
            std::swap(sc.pixels, spare->pixels);
            std::swap(sc.surface, spare->surface);
            std::swap(sc.texture, spare->texture);
            std::swap(sc.phys, spare->phys);
            std::swap(sc.done_slot, spare->done_slot);
            std::swap(sc.done_serial, spare->done_serial);
            std::swap(sc.done_any, spare->done_any);
            std::swap(sc.size, spare->size); // (the size goes with the surface: moved_in's copy is of the spare's)
            std::swap(sc.w, spare->w);
            std::swap(sc.h, spare->h);
            std::swap(sc.vw, spare->vw);
            std::swap(sc.vx, spare->vx);
            flow.note("frame goes into the spare, left", sc.phys, spare->phys);
            // (what the game's buffer held is copied in, for the pixels the frame leaves as they were: the first
            // row, the cracks between some meshes. The chip draws the copy only where nothing solid of the frame
            // covers it, which costs it nothing that shows in a run. KF4_VITA_BETWEEN_COPY=0, a test: without.)
            static const bool copies = !getenv("KF4_VITA_BETWEEN_COPY") || atoi(getenv("KF4_VITA_BETWEEN_COPY")) != 0;
            moved_in = copies;
            counts_.between_spares++;
        } else if (between_on_ && slot < SCREENS && on_display_phys_ != sc.phys && on_screen[sc.phys].load() > 0) {
            counts_.between_spare_busy++;
        }
        // (a frame's first scene in its buffer. The depth from the frame before is not read for it: the game clears it
        // before anything else, and reading it took the chip 1.3 ms of a frame, 4 samples a pixel. One taken up again
        // reads what its first scene kept. KF4_VITA_DEPTH_READ=1: read always, as before)
        static const bool depth_read = getenv("KF4_VITA_DEPTH_READ") && atoi(getenv("KF4_VITA_DEPTH_READ")) != 0;
        const bool afresh = slot < SCREENS && !sc.drawn && !split_open_ && !depth_read;
        if (slot < SCREENS && !sc.drawn && !split_open_) { // (the size its world is drawn at)
            world_marked_ = mark_seen_;
            mark_seen_ = false;
            const bool mirrored = mirror_seen_ && world_marked_ && world_[0].pixels;
            mirror_seen_ = split_mirror_ = false;
            rest_slot_ = -1;
            const int size = frame_size();
            sc.world = size;
            resize(sc, whole_size() ? size : 0);
            if (!whole_size() && (size > 0 || mirrored)) {
                resize(world_[0], size);
                swap_world(sc, world_[0]);
                split_open_ = true;
                split_slot_ = slot;
            }
        }
        const bool rest = slot == rest_slot_;
        SceGxmRenderTarget *target = sc.target ? sc.target : rest && rest_target_ ? rest_target_ : targets_[sc.size];
        SceGxmColorSurface *surface = &sc.surface;
        if (rest && rest_target_) {
            flat_surface(rest_surface_, sc);
            surface = &rest_surface_;
        }
        if (rest) { // (the world's depth is not the rest's: the scene neither reads it nor writes its own, 10 MB each way)
            sceGxmDepthStencilSurfaceSetForceLoadMode(&depth_, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
            sceGxmDepthStencilSurfaceSetForceStoreMode(&depth_, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED);
        }
        const uint64_t begin_from = now_us();
        if (split_open_ && slot == split_slot_) {
            (half ? counts_.worlds_again : counts_.worlds_begun)++;
            if (half) {
                flow.note("the world taken up again", slot, int(vblanks_));
            }
        }
        if (afresh && !sc.depth) {
            sceGxmDepthStencilSurfaceSetForceLoadMode(&depth_, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
        }
        checked(sceGxmBeginScene(context_, test_scene_fail() ? ~0u : sc.target ? SCE_GXM_SCENE_FRAGMENT_SET_DEPENDENCY : 0, target,
                                 nullptr, nullptr, between_on_ && slot < SCREENS ? nullptr : sc.sync,
                                 surface, sc.depth ? sc.depth : &depth_),
                "sceGxmBeginScene");
        sceGxmSetFrontVisibilityTestEnable(context_, SCE_GXM_VISIBILITY_TEST_DISABLED); // (occl_test: never left on)
        if (rest || afresh) {
            sceGxmDepthStencilSurfaceSetForceLoadMode(&depth_, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED);
            sceGxmDepthStencilSurfaceSetForceStoreMode(&depth_, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
        }
        counts_.us_begin_call[slot < SCREENS ? 0 : 1] += now_us() - begin_from;
        // the game's frame: 4:3 in the middle of a screen, the whole of another buffer
        sceGxmSetViewport(context_, sc.vx + sc.vw / 2.0f, sc.vw / 2.0f, float(sc.h) / 2.0f, -(float(sc.h) / 2.0f), 0.5f, 0.5f);
        sceGxmSetCullMode(context_, SCE_GXM_CULL_NONE);
        if (!ending_) {
            drawn_into(slot);
        }
        sc.scenes++;
        open_ = slot;
        scene_from_ = counts_;
        begin_scene_rest();
        last_vertex_ = nullptr;
        last_fragment_ = nullptr;
        texture_set_ = false;
        last_z_ = 0xFFFFFFFFu;
        last_stencil_ = 0xFF;
        last_stream_ = nullptr;
        fragment_uniforms_ = false;
        tape_open_ = false;
        if (between_on_ && slot < SCREENS) {
            if (tape_done_ || tape_slot_ != slot) { // (a frame's first scene)
                tape_.clear();
                tape_arenas_.clear();
                tape_slot_ = slot;
                tape_done_ = tape_bad_ = false;
                tape_moves_ = 0;
                tape_serial_ = 0xFFFFFFFFu;
                tape_split_ = split_open_ && split_slot_ == slot;
                tape_world_size_ = tape_split_ ? screens_[slot].world : 0;
                tape_mirror_ = false;
                // (while the pictures rest, or at 30, nothing is kept: a frame costs what it did)
                tape_live_ = port_frame_interp() && between_active();
            }
            tape_open_ = tape_live_;
            if (tape_open_) {
                tape_arenas_.push_back({prim_arena_, arena_gen_[prim_arena_]});
            }
        }
        if (moved_in) {
            tape_pause(4);
            copy_whole(*spare, slot);
            tape_resume(4);
        }
        draw_held(slot);
    }

    // The whole of a buffer of a screen's size drawn into the scene that is open, on buffer `to`
    void copy_whole(const Screen &f, int to) {
        Setup s;
        s.draw = true;
        s.screen = to;
        s.variant = F_TME | 1 * F_TFX | F_TCC | F_SURF;
        s.blend = blend_of(SCE_GXM_BLEND_FUNC_NONE, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_COLOR_MASK_ALL);
        Bound b;
        const Screen &t = screens_[to];
        b.texture = f.texture;
        sceGxmTextureSetMagFilter(&b.texture, SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetMinFilter(&b.texture, SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetUAddrMode(&b.texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(&b.texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
        s.texture = &b;
        uint8_t *v = static_cast<uint8_t *>(take_prims(6 * PRIM_VERTEX, 16));
        if (v && apply(s, prim_program_, 0)) {
            const int corner[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
            const float edge = float(t.w) / t.vw; // (the whole buffer: the view is the middle of it)
            for (int i = 0; i < 6; i++) {
                float q[7] = {corner[i][0] ? edge : -edge, corner[i][1] ? -1.0f : 1.0f, 0.0f, 1.0f,
                              corner[i][0] ? float(f.w) / float(f.stride) : 0.0f, corner[i][1] ? 1.0f : 0.0f, 1.0f};
                memcpy(v + i * PRIM_VERTEX, q, sizeof(q));
                memset(v + i * PRIM_VERTEX + 28, 0x80, 4);
            }
            stream(v);
            checked(draw_call(prim_indices_, 6, false), "sceGxmDraw (a buffer's copy)");
        }
        texture_set_ = false; // (b is gone)
    }

    // A draw into a buffer met (now, or kept for its scene): the GS's memory there is the buffer's
    void drawn_into(int slot) {
        Screen &sc = screens_[slot];
        if (slot < SCREENS) {
            sc.gh = lines_;
            sc.blocks = uint32_t(lines_) * 640 * 4 / 256;
        }
        if (slot != SNAPSHOT) {
            sc.live = true;
            sc.used = ++clock_;
        }
    }

    bool small_target(int slot) const { return slot >= SCREENS && slot < SNAPSHOT && screens_[slot].target != nullptr; }

    bool has_held(int slot) const {
        for (const Held &h : held_) {
            if (h.slot == slot) {
                return true;
            }
        }
        return false;
    }

    // The batches kept for the buffer whose scene has just begun, drawn in their order
    void draw_held(int slot) {
        if (held_.empty()) {
            return;
        }
        size_t kept = 0;
        for (size_t i = 0; i < held_.size(); i++) {
            Held &h = held_[i];
            if (h.slot != slot) {
                if (kept != i) {
                    held_[kept] = h;
                }
                kept++;
                continue;
            }
            uint8_t *v = static_cast<uint8_t *>(take_prims(h.count * PRIM_VERTEX, 4));
            h.setup.texture = h.textured ? &h.bound : nullptr;
            if (!v || !apply(h.setup, prim_program_, 0)) {
                continue;
            }
            memcpy(v, hold_.base + h.at, size_t(h.count) * PRIM_VERTEX);
            stream(v);
            checked(draw_call(prim_indices_, h.count),
                    "sceGxmDraw (primitives kept)");
            counts_.prim_batches++;
        }
        held_.resize(kept);
        texture_set_ = false; // (a kept batch's texture is gone with it)
        if (held_.empty()) {
            hold_.used = 0;
        }
    }

    // The heap's valve (2026-12-21). The C heap (100 MB: port/platform/vita.c) holds the game's meshes (port/render),
    // the copies of the upload blocks, the texture store and the renderer's own tables, each kept within a limit of its
    // own, which together are more than the heap: after 35 minutes of play, or 16 maps loaded one after another, it ran
    // out (the save's dialog never came; an allocation failed). Every 64 scenes: past 65 MB used the meshes and the
    // copies keep less (rd_heap_tight); past 78 all the renderer keeps is let go between two scenes, as when the
    // chip's memory for models is full, at most once in 300 scenes. (A map's load brings 10 MB at once: past 80 and 90
    // the survey of every map still ran it out.)
    void heap_valve() {
        const size_t used = mallinfo().uordblks, size = size_t(_newlib_heap_size_user);
        const int tight = used > size / 100 * 65;
        if (tight != __atomic_load_n(&rd_heap_tight, __ATOMIC_RELAXED)) {
            __atomic_store_n(&rd_heap_tight, tight, __ATOMIC_RELAXED);
            fprintf(stderr, "[vita gs] the C heap %s: %u KB used\n", tight ? "nearly full, its stores keep less" : "has room again",
                    unsigned(used >> 10));
        }
        if (used > size / 100 * 78 && counts_.scenes - last_heap_reset_ >= 300 && !reset_wanted_) {
            fprintf(stderr, "[vita gs] the C heap %u KB used: all the renderer keeps let go\n", unsigned(used >> 10));
            last_heap_reset_ = counts_.scenes;
            reset_wanted_ = true;
            counts_.heap_resets++;
        }
    }

    // (a scene begun: counted, and the developers' lines about the scenes so far)
    void begin_scene_rest() {
        counts_.scenes++;
        port_vita_scenes++;
        if (counts_.scenes % 64 == 0) {
            heap_valve();
        }
        static const uint64_t memory_every = getenv("KF4_VITA_GS_MEMORY") ? strtoull(getenv("KF4_VITA_GS_MEMORY"), nullptr, 0) : 0;
        if (memory_every && counts_.scenes % memory_every == 0) {
            print_memory("now");
        }
        if (times_every_ && counts_.scenes % times_every_ == 0) {
            const Counts &c = counts_, &b = before_;
            double n = double(times_every_);
            fprintf(stderr,
                    "[vita gs] a scene of the last %llu (to %llu): %.2f ms native (%.0f draws, %.0f runs, %.0f triangles, %.0f "
                    "uniform sets: %.2f fetch and maths, %.2f meshes, %.2f register writes, %.2f setups, %.2f applying, "
                    "%.2f uniforms, %.2f draws; of the writes %.2f before PRIM, %.0f A+D writes), %.2f ms primitives (%.0f in %.0f batches), %.2f ms uploads (%.0f the same), "
                    "%.2f ms ending; runs met %.0f (%.0f empty), textures bound anew %.0f, CLUT loads %.0f, uploads %.0f\n",
                    (unsigned long long)times_every_, (unsigned long long)c.scenes, double(c.us_native - b.us_native) / 1000.0 / n,
                    double(c.draws - b.draws) / n, double(c.runs - b.runs) / n, double(c.triangles - b.triangles) / n,
                    double(c.vertex_uniforms - b.vertex_uniforms) / n, double(parts_us_[0]) / 1000.0 / n,
                    double(parts_us_[1]) / 1000.0 / n, double(parts_us_[2]) / 1000.0 / n, double(parts_us_[3]) / 1000.0 / n,
                    double(parts_us_[4]) / 1000.0 / n, double(parts_us_[5]) / 1000.0 / n, double(parts_us_[6]) / 1000.0 / n,
                    double(parts_us_[7]) / 1000.0 / n, double(c.ad_writes - b.ad_writes) / n,
                    double(c.us_prims - b.us_prims) / 1000.0 / n, double(c.prims - b.prims) / n,
                    double(c.prim_batches - b.prim_batches) / n, double(c.us_uploads - b.us_uploads) / 1000.0 / n,
                    double(c.uploads_same - b.uploads_same) / n, double(c.us_scene - b.us_scene) / 1000.0 / n,
                    double(c.runs_seen - b.runs_seen) / n, double(c.runs_empty - b.runs_empty) / n,
                    double(c.bind_misses - b.bind_misses) / n, double(c.clut_loads - b.clut_loads) / n,
                    double(c.uploads_all - b.uploads_all) / n);
            fprintf(stderr,
                    "[vita gs] a scene of the last %llu: of the native time, the skinned models': %.2f ms fetch and maths, "
                    "%.2f meshes, %.2f register writes, %.2f out-of-view tests, %.2f setups and applying, %.2f uniforms and draws; "
                    "out of view %.0f whole meshes, %.0f runs of the maps' and %.0f of the skinned models'\n",
                    (unsigned long long)times_every_, double(parts_us_[8]) / 1000.0 / n, double(parts_us_[9]) / 1000.0 / n,
                    double(parts_us_[10]) / 1000.0 / n, double(parts_us_[11]) / 1000.0 / n, double(parts_us_[12]) / 1000.0 / n,
                    double(parts_us_[13]) / 1000.0 / n, double(c.meshes_culled - b.meshes_culled) / n,
                    double(c.runs_culled - b.runs_culled) / n,
                    double(c.skinned_culled - b.skinned_culled) / n);
            fprintf(stderr,
                    "[vita gs] a scene of the last %llu: in the packet reader by path 1, 2, 3: %.2f ms (%.0f packets, %.1f KB), "
                    "%.2f ms (%.0f, %.1f KB), %.2f ms (%.0f, %.1f KB); the longest packet %.2f ms (path %d, %u bytes)\n",
                    (unsigned long long)times_every_, double(feed_us_[1]) / 1000.0 / n, double(feed_calls_[1]) / n,
                    double(feed_bytes_[1]) / 1024.0 / n, double(feed_us_[2]) / 1000.0 / n, double(feed_calls_[2]) / n,
                    double(feed_bytes_[2]) / 1024.0 / n, double(feed_us_[3]) / 1000.0 / n, double(feed_calls_[3]) / n,
                    double(feed_bytes_[3]) / 1024.0 / n, double(feed_longest_) / 1000.0, feed_longest_path_,
                    unsigned(feed_longest_bytes_));
            fprintf(stderr, "[vita gs] the longest packet: %.2f ms in a copy inside the GS's memory, %.2f ms drawing the primitives kept, "
                            "%.2f ms loading a palette no upload names, %.2f ms in uploads; its words:",
                    double(feed_longest_parts_[0]) / 1000.0, double(feed_longest_parts_[1]) / 1000.0,
                    double(feed_longest_parts_[2]) / 1000.0, double(feed_longest_parts_[3]) / 1000.0);
            for (size_t i = 0; i + 8 <= std::min<size_t>(feed_longest_bytes_, sizeof(feed_longest_copy_)); i += 8) {
                uint64_t w;
                memcpy(&w, feed_longest_copy_ + i, 8);
                fprintf(stderr, " %llx", (unsigned long long)w);
            }
            fprintf(stderr, "\n");
            memset(feed_us_, 0, sizeof(feed_us_));
            memset(feed_calls_, 0, sizeof(feed_calls_));
            memset(feed_bytes_, 0, sizeof(feed_bytes_));
            feed_longest_ = 0;
            feed_printed_ = true;
            memset(parts_us_, 0, sizeof(parts_us_));
            before_ = counts_;
        }
    }

    // (next: the buffer whose scene begins at once, which draws its own kept batches)
    void end_scene(int next = -1) {
        if (effects_waiting_ != 0 && open_ == effect_groups_[0].s.screen) { // (a draw among them that reads the frame)
            effects_flush();
        }
        Stage stage(ST_SCENE);
        uint64_t t0 = now_us();
        if (open_ < SCREENS) {
            tape_pause(1);
            vis_draw();
            tape_resume(1);
            // (the bars are always in the picture: the proof, for the answer, that the chip counts)
            const bool proof = vis_[open_].asked;
            if (proof) {
                sceGxmSetFrontVisibilityTestEnable(context_, SCE_GXM_VISIBILITY_TEST_ENABLED);
                sceGxmSetFrontVisibilityTestIndex(context_, 3);
            }
            bars();
            if (proof) {
                sceGxmSetFrontVisibilityTestEnable(context_, SCE_GXM_VISIBILITY_TEST_DISABLED);
            }
            if (hud_ && !hud_hide_ && !(split_open_ && open_ == split_slot_)) { // (over the world drawn smaller: later)
                hud_draw();
            }
        }
        scene_serial_++;
        const uint32_t want_before = notify_want_[prim_arena_];
        notify_want_[prim_arena_] = uint32_t(scene_serial_);
        SceGxmNotification n = {&notify_[prim_arena_], uint32_t(scene_serial_)};
        if (between_on_ && open_ < SCREENS) {
            // (the comment at on_screen) the chip draws the scene from here on: not into a buffer that is on the screen
            // with another queued after it. One the game draws into while it shows it is drawn into as ever.
            Screen &sc = screens_[open_];
            // (nor is a world drawn small: it goes into world_[0], which is never on the screen)
            if (!(split_open_ && open_ == split_slot_) && on_display_phys_ != sc.phys && on_screen[sc.phys].load() > 0) {
                const uint64_t from = now_us();
                flow.note("waits for buffer", sc.phys);
                for (int i = 0; i < 300 && on_screen[sc.phys].load() > 0; i++) { // (30 ms at most: never for good)
                    sceKernelDelayThread(100);
                }
                flow.note("waited for buffer", sc.phys);
                counts_.between_waits++;
                counts_.us_between_waits += now_us() - from;
                screen_waited(now_us() - from);
            }
            sc.done_slot = uint32_t(prim_arena_);
            sc.done_serial = uint32_t(scene_serial_);
            sc.done_any = true;
        }
        // (KF4_VITA_SCENE_TIME=1, a measurement that slows the run: the chip's time for each of the screens' scenes,
        // the chip waited for before the scene's end and after it)
        static const bool scene_time = getenv("KF4_VITA_SCENE_TIME") != nullptr;
        if (scene_time) {
            sceGxmFinish(context_);
        }
        const uint64_t end_from = now_us();
        SceGxmNotification vertices = {&notify_[FLOW_NOTIFY + prim_arena_], uint32_t(scene_serial_)};
        if (checked(sceGxmEndScene(context_, flow.events ? &vertices : nullptr, &n), "sceGxmEndScene") < 0) {
            // (it was never begun: the chip was given nothing and will never write its number, which the next use of this
            // memory and the screen would wait for, for good. The frame is lost, and the game goes on.)
            notify_want_[prim_arena_] = want_before;
            screens_[open_].done_any = false;
            if (open_ < SCREENS) {
                vis_[open_].asked = false;
            }
            counts_.scenes_refused++;
        }
        flow.note(open_ >= SCREENS ? "scene ended: small, buffer and number" : split_open_ && open_ == split_slot_ ? "scene ended: world, buffer and number"
                  : "scene ended: whole or rest, buffer and number", open_ < SCREENS ? screens_[open_].phys : open_, int(scene_serial_));
        counts_.us_end_call[open_ < SCREENS ? 0 : 1] += now_us() - end_from;
        if (scene_time) {
            sceGxmFinish(context_);
            (open_ < SCREENS ? counts_.us_scene_gpu : counts_.us_small_gpu) += now_us() - end_from;
            (open_ < SCREENS ? counts_.scene_gpu_n : counts_.small_gpu_n)++;
            if (open_ < SCREENS && split_open_ && open_ == split_slot_) {
                counts_.us_world_gpu += now_us() - end_from;
                counts_.world_gpu_n++;
            } else if (open_ < SCREENS && open_ == rest_slot_) {
                counts_.us_rest_gpu += now_us() - end_from;
                counts_.rest_gpu_n++;
            }
        }
        tape_open_ = false;
        if (open_ < SCREENS && vis_[open_].asked) {
            vis_[open_].asked = false;
            vis_[open_].pending = true;
            vis_[open_].arena = prim_arena_;
            vis_[open_].want = uint32_t(scene_serial_);
        }
        // (KF4_VITA_GS_LOG_SCENES=N: what each of 60 scenes from the Nth drew)
        static const uint64_t log_from = getenv("KF4_VITA_GS_LOG_SCENES") ? strtoull(getenv("KF4_VITA_GS_LOG_SCENES"), nullptr, 0) : 0;
        if (log_from && counts_.scenes >= log_from && counts_.scenes < log_from + 60) {
            fprintf(stderr, "[vita gs] vblank %llu scene %llu on buffer %d (FBP %u): %llu primitives in %llu batches, %llu native draws, "
                            "%llu reads of buffers\n",
                    (unsigned long long)vblanks_, (unsigned long long)counts_.scenes, open_, screens_[open_].fbp,
                    (unsigned long long)(counts_.prims - scene_from_.prims),
                    (unsigned long long)(counts_.prim_batches - scene_from_.prim_batches),
                    (unsigned long long)(counts_.draws - scene_from_.draws),
                    (unsigned long long)(counts_.surface_reads - scene_from_.surface_reads));
        }
        screens_[open_].drawn = true;
        if (open_ < SCREENS && open_ != frame_last_) {
            frame_before_ = frame_last_;
            frame_last_ = open_;
        }
        int ended = open_;
        open_ = -1;
        if (!held_.empty() && !small_target(ended) && !ending_) {
            // (what the game drew into its small buffers while this scene was open)
            ending_ = true;
            for (int i = SCREENS; i < SNAPSHOT; i++) {
                if (i != next && small_target(i) && has_held(i)) {
                    begin_scene(i);
                    end_scene();
                }
            }
            ending_ = false;
        }
        counts_.us_scene += now_us() - t0;
    }

    // ---- The counts on the screen (KF4_VITA_HUD=1; docs/port/VITA.md, "The counts on the screen") ----
    // Four lines over the picture's top right corner, each the average of the second before: the frames shown a second
    // and the time a vblank took; the chip's draw calls a frame; the game's loops for each millisecond its thread was
    // at work, and that work for one loop; the DMA thread's work for one frame, which is the frame drawn. A frame is a
    // vblank at which the game had drawn into the buffer on the screen. The text is the last draw of every scene of a
    // screen's (the game goes back to a frame after drawing into its other buffers, and the scene open at the vblank is
    // often not the frame's), so a frame the game reads back has it too, and it is left out while a picture is about
    // to be written (hud_hide_: --dump-frames compares them). It moves a pixel a minute, for a screen that keeps what stays on it.
    struct HudAt {
        uint32_t us = 0, frames = 0, vblanks = 0, draws = 0, game_idle = 0, dma_work = 0;
    };

    void hud_quad(std::vector<uint8_t> &out, float x0, float y0, float x1, float y1, const uint8_t *colour) {
        if (out.size() + 6 * PRIM_VERTEX > size_t(HUD_VERTICES) * PRIM_VERTEX) {
            return;
        }
        // (pixels of the screen to the view's clip space: the frame's edges are at 1 across, the screen's down)
        const float cx0 = (x0 - SCREEN_W / 2.0f) / (view_w_ / 2.0f), cx1 = (x1 - SCREEN_W / 2.0f) / (view_w_ / 2.0f);
        const float cy0 = 1.0f - 2.0f * y0 / SCREEN_H, cy1 = 1.0f - 2.0f * y1 / SCREEN_H;
        const int corner[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
        size_t at = out.size();
        out.resize(at + 6 * PRIM_VERTEX);
        for (int i = 0; i < 6; i++) {
            float f[7] = {corner[i][0] ? cx1 : cx0, corner[i][1] ? cy1 : cy0, 0.0f, 1.0f, 0, 0, 1};
            memcpy(&out[at + i * PRIM_VERTEX], f, sizeof(f));
            memcpy(&out[at + i * PRIM_VERTEX + 28], colour, 4);
        }
    }

    // The lines as triangles, in the next of the buffers (the chip may still be reading the one before)
    void hud_write(const char lines[HUD_LINES][48]) {
        const float scale = 2.0f, advance = 6 * scale, line = 9 * scale;
        const uint8_t black[4] = {0, 0, 0, 255}, grey[4] = {205, 205, 205, 255};
        size_t longest = 0;
        for (uint32_t l = 0; l < HUD_LINES; l++) {
            longest = std::max(longest, strlen(lines[l]));
        }
        // (the top right corner: the game's own gauges are on the left. The box only grows, and moves a pixel a minute:
        // the frozen frame behind a menu has the counts in it, and a box that changed with its text left their edge
        // showing beside it, blinking once a second)
        longest = hud_longest_ = std::max(hud_longest_, longest);
        const uint32_t moves = hud_moves_++ / 60;
        const float left = float(SCREEN_W) - 14.0f - float(longest) * advance - float(moves % 16);
        const float top = 14.0f + float((moves / 16) % 8);
        hud_text_.clear();
        hud_quad(hud_text_, left - 6, top - 6, left + float(longest) * advance + 4, top + HUD_LINES * line + 2, black);
        for (uint32_t l = 0; l < HUD_LINES; l++) {
            for (size_t n = 0; lines[l][n]; n++) {
                const char *rows = nullptr;
                for (const HudGlyph &g : hud_font) {
                    if (g.c == lines[l][n]) {
                        rows = g.rows;
                    }
                }
                if (!rows) {
                    continue;
                }
                const float x = left + float(n) * advance, y = top + float(l) * line;
                for (int r = 0; r < 7; r++) {
                    for (int c = 0; c < 5; c++) { // (a row's lit pixels, each stretch of them one rectangle)
                        if (rows[r * 5 + c] != '#') {
                            continue;
                        }
                        int from = c;
                        while (c + 1 < 5 && rows[r * 5 + c + 1] == '#') {
                            c++;
                        }
                        hud_quad(hud_text_, x + from * scale, y + r * scale, x + (c + 1) * scale, y + (r + 1) * scale, grey);
                    }
                }
            }
        }
        hud_buffer_ = (hud_buffer_ + 1) % HUD_BUFFERS;
        memcpy(hud_vertices_[hud_buffer_], hud_text_.data(), hud_text_.size());
        hud_count_ = uint32_t(hud_text_.size() / PRIM_VERTEX);
    }

    // A vblank: once a second, the lines made again from what the second held
    // The counts shown or not from here on. Their memory is taken the first time they are.
    void hud_switch(bool on) {
        for (uint32_t i = 0; on && i < HUD_BUFFERS; i++) {
            if (!hud_vertices_[i]) {
                hud_vertices_[i] = static_cast<uint8_t *>(gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                                                    HUD_VERTICES * PRIM_VERTEX, SCE_GXM_MEMORY_ATTRIB_READ));
            }
            if (!hud_vertices_[i]) {
                on = false;
                port_extra_set(PORT_EXTRA_PERFORMANCE, 0); // (no memory for it: not asked for again)
            }
        }
        hud_ = on;
        hud_started_ = false;
        hud_count_ = 0;
        port_hud = on || rec_on.load(std::memory_order_relaxed) != 0;
    }

    // A vblank's line of the performance recording (rec_writer), while the Extras page's switch is on
    void record_vblank(bool flipped) {
        const bool on = port_extra(PORT_EXTRA_RECORD) != 0 && !port_session_waiting();
        if (on != (rec_on.load(std::memory_order_relaxed) != 0)) {
            if (on && rec_thread < 0) {
                rec_thread = sceKernelCreateThread("kf4-perf-record", rec_writer, 0xB0, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, nullptr);
                if (rec_thread >= 0) {
                    sceKernelStartThread(rec_thread, 0, nullptr);
                }
            }
            rec_dma_thread.store(sceKernelGetThreadId(), std::memory_order_relaxed);
            rec_on.store(on, std::memory_order_release);
            rec_started_ = false;
            rec_.start = 0;
            port_hud = hud_ || on; // (the game's and the DMA thread's times are taken while either wants them)
        }
        if (!on || (rec_started_ && !flipped)) {
            return; // (a line for each frame shown: the renderer's thread meets the vblanks in bursts)
        }
        const uint64_t now = now_us();
        const uint32_t idle = port_hud_game_idle_us, dma = port_hud_dma_work_us;
        const double disc = port_hitch_disc_ms;
        if (rec_started_) {
            RecLine &r = rec_ring[rec_put.load(std::memory_order_relaxed) % REC_RING];
            const uint32_t vblank_us = uint32_t(now - rec_.at), idle_us = idle - rec_.idle;
            float xzh[3] = {0, 0, 0};
            r.us = uint32_t(now - rec_.start);
            r.vblank_us = vblank_us;
            r.game_us = idle_us < vblank_us ? vblank_us - idle_us : 0;
            r.dma_us = dma - rec_.dma;
            r.chip_us = rec_chip_us.exchange(0, std::memory_order_relaxed);
            r.screen_us = rec_screen_us.exchange(0, std::memory_order_relaxed);
            r.disc_us = uint32_t(std::max(0.0, disc - rec_.disc) * 1000.0);
            r.draws = uint32_t(draw_calls - rec_.draws);
            r.triangles = uint32_t(counts_.triangles - rec_.triangles);
            r.uploads = uint32_t(counts_.uploads_all - rec_.uploads);
            r.upload_kb = uint32_t((counts_.texture_bytes - rec_.upload_bytes) >> 10);
            r.resets = uint32_t(counts_.resets - rec_.resets);
            r.between = uint32_t(counts_.between_shown - rec_.between);
            r.flipped = flipped;
            r.size = uint8_t(dynres_want.load(std::memory_order_relaxed));
            rec_vblank.store(uint32_t(vblanks_), std::memory_order_relaxed);
            r.mhz_div4 = uint8_t(port_vita_mhz() / 4);
            r.map = int16_t(SaveViews_Where(xzh));
            r.x = xzh[0];
            r.z = xzh[1];
            r.heading = xzh[2];
            int begun;
            r.vblank = uint32_t(vblanks_ - port_session_base(&begun)); // (as a recorded session counts them)
            r.waited_us = waited_us_;
            r.stayed = rec_stayed.exchange(0, std::memory_order_relaxed);
            r.flips = rec_flips.exchange(0, std::memory_order_relaxed);
            r.rest = uint32_t(vblanks_ < slow_until_) + 2u * uint32_t(vblanks_ < between_off_until_);
            rec_put.fetch_add(1, std::memory_order_release);
        }
        rec_started_ = true;
        waited_us_ = 0;
        if (!rec_.start) {
            rec_.start = now;
        }
        rec_.at = now;
        rec_.idle = idle;
        rec_.dma = dma;
        rec_.disc = disc;
        rec_.draws = draw_calls;
        rec_.triangles = counts_.triangles;
        rec_.uploads = counts_.uploads_all;
        rec_.upload_bytes = counts_.texture_bytes;
        rec_.resets = counts_.resets;
        rec_.between = counts_.between_shown;
    }

    void hud_sample() {
        HudAt now;
        now.us = port_hud_us();
        now.frames = hud_frames_;
        now.vblanks = uint32_t(vblanks_);
        now.draws = draw_calls;
        now.game_idle = port_hud_game_idle_us;
        now.dma_work = port_hud_dma_work_us;
        if (!hud_started_) {
            hud_started_ = true;
            hud_before_ = now;
            return;
        }
        const HudAt &b = hud_before_;
        const uint32_t us = now.us - b.us, frames = now.frames - b.frames, vblanks = now.vblanks - b.vblanks;
        if (us < 1000000) {
            return;
        }
        char lines[HUD_LINES][48];
        snprintf(lines[0], sizeof(lines[0]), "FPS %.1f  VBLANK %.1f MS", double(frames) * 1e6 / us,
                 vblanks ? us / 1000.0 / vblanks : 0.0);
        if (frames) {
            // (the game's thread at work: not asleep until a vblank, not in the port's waits for the DMA thread)
            const uint32_t idle = now.game_idle - b.game_idle;
            const double work_ms = idle < us ? (us - idle) / 1000.0 : 0.0;
            snprintf(lines[1], sizeof(lines[1]), "DRAW CALLS %u", unsigned((now.draws - b.draws) / frames));
            snprintf(lines[2], sizeof(lines[2]), "LOGIC %.3f LOOPS/MS (%.1f MS)", work_ms > 0 ? frames / work_ms : 0.0,
                     work_ms / frames);
            snprintf(lines[3], sizeof(lines[3]), "FRAME DRAW %.1f MS", (now.dma_work - b.dma_work) / 1000.0 / frames);
        } else {
            snprintf(lines[1], sizeof(lines[1]), "DRAW CALLS -");
            snprintf(lines[2], sizeof(lines[2]), "LOGIC -");
            snprintf(lines[3], sizeof(lines[3]), "FRAME DRAW -");
        }
        hud_before_ = now;
        hud_write(lines);
    }

    // In the scene that is open, a screen's: the lines
    void hud_draw() {
        Setup s;
        s.draw = true;
        s.screen = open_;
        s.blend = SCE_GXM_COLOR_MASK_ALL;
        if (!hud_count_ || !apply(s, prim_program_, 0)) {
            return;
        }
        stream(hud_vertices_[hud_buffer_]);
        // (not one of the draw calls counted)
        checked(draw_call(prim_indices_, hud_count_, false), "sceGxmDraw (the counts)");
    }

    // Black over what a draw left beside the game's frame (the chip clips whole tiles, not the view's edge)
    // (a picture as wide as the screen has none: they are drawn over all of it writing nothing, for the count, and
    // 10 pixels wide over the picture's edges while they say how a quick save went)
    void bars() {
        // (in the view's clip space, where the frame's edges are at 1: the screen's, and the bars' inner edges)
        const float out = SCREEN_W / view_w_;
        float in = 1.0f;
        Setup s;
        s.draw = true;
        s.screen = open_;
        s.blend = SCE_GXM_COLOR_MASK_ALL;
        if (view_w_ >= float(SCREEN_W) || movie_in_scene_) { // (a replacement movie's picture is as wide as the screen)
            if (notice_left_ > 0) {
                in = 1.0f - 20.0f / SCREEN_W;
            } else {
                in = 0.0f;
                s.blend = blend_of(SCE_GXM_BLEND_FUNC_NONE, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_COLOR_MASK_NONE);
            }
        }
        uint8_t *v = static_cast<uint8_t *>(take_prims(12 * PRIM_VERTEX, 16));
        if (!v) {
            return;
        }
        const float x[4] = {-out, -in, in, out};
        const int corner[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
        for (int side = 0; side < 2; side++) {
            for (int i = 0; i < 6; i++) {
                float f[7] = {x[side * 2 + corner[i][0]], corner[i][1] ? 1.0f : -1.0f, 0.0f, 1.0f, 0, 0, 1};
                memcpy(v, f, sizeof(f));
                memcpy(v + 28, bar_colour_, 4);
                v += PRIM_VERTEX;
            }
        }
        static const bool test = getenv("KF4_VITA_GS_TEST") != nullptr;
        uint32_t count = 12;
        if (test) { // (a green square in the middle of every scene: the chip draws, whatever the game's draws do)
            if (uint8_t *t = static_cast<uint8_t *>(take_prims(6 * PRIM_VERTEX, 4))) {
                for (int i = 0; i < 6; i++) {
                    float f[7] = {corner[i][0] ? 0.2f : -0.2f, corner[i][1] ? 0.2f : -0.2f, 0.0f, 1.0f, 0, 0, 1};
                    memcpy(t + i * PRIM_VERTEX, f, sizeof(f));
                    const uint8_t green[4] = {0, 255, 0, 255};
                    memcpy(t + i * PRIM_VERTEX + 28, green, 4);
                }
                count = t == v ? 18 : 12;
            }
        }
        apply(s, prim_program_, 0);
        stream(v - 12 * PRIM_VERTEX);
        checked(draw_call(prim_indices_, count),
                "sceGxmDraw (the bars)");
        if (movie_in_scene_) { // (a replacement movie's picture has no frame's edges to mend)
            movie_in_scene_ = false;
            return;
        }
        if (!reopened_) { // (a scene taken up again has its own there)
            edges();
        }
        if (edges_ > 0 && open_ < SCREENS) {
            edge_lines();
        }
    }

    // The loading screen (port_loading_brightness): the Idol of Sorrow's picture at the bottom right of the frame on
    // the screen, which is black while the game loads, drawn again each vblank at the brightness of the moment. Its
    // picture is over black already, so it is drawn without blending and covers the last vblank's.
    // A system dialog (the saved data's list: port/platform/vita_save_dialog.c) over the last picture of the game: the
    // game is stopped while it is up, its thread calling sceGsSyncV, so each vblank the picture that was on the screen
    // as it opened is copied into a buffer not on the screen, the system draws its dialog over it
    // (sceCommonDialogUpdate) and that buffer is put on the screen. False when the dialog has gone (the game's frames
    // go on). The copy and the dialog's depth are main memory of their own, kept for the next dialog: from the C heap,
    // full after a long play and in pieces, the 2 MB were not found and the dialog never came (2026-12-21). Without
    // them, the dialog is drawn over black.
    bool dialog_vblank() {
        constexpr uint32_t BYTES = SCREEN_STRIDE * SCREEN_H * 4;
        if (!dialog_wanted.load(std::memory_order_acquire)) {
            sceGxmDisplayQueueFinish();
            dialog_open_ = false;
            return false;
        }
        if (shown_ < 0 || shown_ >= SCREENS) {
            return false;
        }
        if (!dialog_open_) {
            dialog_open_ = true;
            flush_prims();
            if (open_ >= 0) {
                end_scene();
            }
            sceGxmFinish(context_);
            sceGxmDisplayQueueFinish();
            if (dialog_depth_ == nullptr) { // (kept: 2 MB of the main memory, the next dialog's too)
                dialog_depth_ = gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                          ((SCREEN_W + 31) & ~31u) * ((SCREEN_H + 31) & ~31u) * 4,
                                          SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
            }
            if (dialog_backdrop_ == nullptr) {
                dialog_backdrop_ = static_cast<uint8_t *>(memory_block("kf4_dialog", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, BYTES));
            }
            if (dialog_backdrop_ == nullptr || dialog_depth_ == nullptr) {
                fprintf(stderr, "[vita gs] no memory for a dialog's picture: drawn over black\n");
            }
            if (dialog_backdrop_ == nullptr) {
            } else if (screens_[shown_].size != 0) { // (drawn at a smaller size: the dialog is over the whole size's)
                upscale(screens_[shown_].pixels, screens_[shown_].size, reinterpret_cast<uint32_t *>(dialog_backdrop_), SCREEN_STRIDE);
            } else {
                memcpy(dialog_backdrop_, screens_[shown_].pixels, BYTES);
            }
        }
        const int b = (shown_ + 1) % SCREENS;
        Screen &sc = screens_[b];
        resize(sc, 0); // (the dialog draws the whole size)
        sceGxmDisplayQueueFinish(); // (it is not on the screen, nor queued for it)
        // (KF4_VITA_DIALOG_SHOT=N, a test: the dialog's picture after N vblanks to dialog.raw in the data folder,
        // SCREEN_STRIDE pixels across)
        static int shot_at = getenv("KF4_VITA_DIALOG_SHOT") ? atoi(getenv("KF4_VITA_DIALOG_SHOT")) : 0;
        if (shot_at > 0 && --shot_at == 0) {
            char path[512];
            snprintf(path, sizeof(path), "%s/dialog.raw", port_data_dir());
            uint8_t *copy = static_cast<uint8_t *>(malloc(BYTES));
            FILE *f = copy ? fopen(path, "wb") : nullptr;
            if (f) {
                memcpy(copy, screens_[shown_].pixels, BYTES);
                fwrite(copy, 1, BYTES, f);
                fclose(f);
                fprintf(stderr, "[vita gs] the dialog's picture: %s\n", path);
            }
            free(copy);
        }
        if (dialog_backdrop_ != nullptr) {
            sceDmacMemcpy(sc.pixels, dialog_backdrop_, BYTES);
        } else {
            sceDmacMemset(sc.pixels, 0, BYTES);
        }
        SceCommonDialogUpdateParam update;
        memset(&update, 0, sizeof(update));
        update.renderTarget.colorFormat = SCE_GXM_COLOR_FORMAT_A8B8G8R8;
        update.renderTarget.surfaceType = SCE_GXM_COLOR_SURFACE_LINEAR;
        update.renderTarget.width = SCREEN_W;
        update.renderTarget.height = SCREEN_H;
        update.renderTarget.strideInPixels = SCREEN_STRIDE;
        update.renderTarget.colorSurfaceData = sc.pixels;
        update.renderTarget.depthSurfaceData = dialog_depth_;
        update.displaySyncObject = between_on_ ? flip_sync_[~flips_ & 1] : sc.sync; // (the one show queues it with)
        sceCommonDialogUpdate(&update);
        show(sc);
        shown_ = b;
        sc.drawn = false;
        sc.live = false;
        return true;
    }

    void loading_vblank() {
        const int bright = port_loading_brightness();
        if (bright < 0 || shown_ < 0 || shown_ >= SCREENS) {
            return;
        }
        if (!idol_ready_) {
            const unsigned char *pixels = port_loading_picture();
            if (idol_tried_ || !pixels) {
                return;
            }
            idol_tried_ = true;
            void *memory = gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 256 * 128 * 4, SCE_GXM_MEMORY_ATTRIB_READ);
            if (!memory || sceGxmTextureInitLinear(&idol_.texture, memory, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 256, 128, 1) < 0) {
                return;
            }
            memcpy(memory, pixels, 256 * 128 * 4);
            sceGxmTextureSetMagFilter(&idol_.texture, SCE_GXM_TEXTURE_FILTER_LINEAR);
            sceGxmTextureSetMinFilter(&idol_.texture, SCE_GXM_TEXTURE_FILTER_LINEAR);
            sceGxmTextureSetUAddrMode(&idol_.texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
            sceGxmTextureSetVAddrMode(&idol_.texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
            idol_ready_ = true;
        }
        // (a frame the game had begun when the load stopped it is ended, and goes on after as when the game draws into
        // another buffer: apply)
        Setup s;
        s.draw = true;
        s.screen = shown_;
        s.variant = F_TME | F_TCC | F_SURF; // (modulated: the vertices' colour is the brightness)
        s.blend = blend_of(SCE_GXM_BLEND_FUNC_NONE, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_COLOR_MASK_ALL);
        s.texture = &idol_;
        uint8_t *v = static_cast<uint8_t *>(take_prims(6 * PRIM_VERTEX, 16));
        if (v && apply(s, prim_program_, 0)) {
            // (the statue fills the middle half of its picture's width; the picture is kept at half height, so the
            // middle half is as tall again as it is wide)
            const float tall = 112.0f, wide = tall / 2.0f, right = 34.0f, bottom = 24.0f; // (the screen's pixels)
            const float x1 = 1.0f - 2.0f * right / view_w_, x0 = x1 - 2.0f * wide / view_w_; // (the whole size's pixels)
            const float y0 = -1.0f + 2.0f * bottom / float(SCREEN_H), y1 = y0 + 2.0f * tall / float(SCREEN_H);
            const int corner[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
            const uint8_t c = uint8_t(std::min(bright, 128));
            const uint8_t colour[4] = {c, c, c, 0x80};
            for (int i = 0; i < 6; i++) {
                const float q[7] = {corner[i][0] ? x1 : x0, corner[i][1] ? y0 : y1, 0.0f, 1.0f,
                                    corner[i][0] ? 0.75f : 0.25f, corner[i][1] ? 1.0f : 0.0f, 1.0f};
                memcpy(v + i * PRIM_VERTEX, q, sizeof(q));
                memcpy(v + i * PRIM_VERTEX + 28, colour, 4);
            }
            stream(v);
            checked(draw_call(prim_indices_, 6), "sceGxmDraw (the loading screen)");
            // (KF4_VITA_LOADING_SHOT=1, a test: the screen at its first few draws written as shot_9000_<i>.raw)
            static const bool shoot = getenv("KF4_VITA_LOADING_SHOT") != nullptr;
            static int shots = 0;
            if (shoot && shots < 8 && (bright >= 120 || shots == 0)) {
                end_scene();
                sceGxmFinish(context_);
                char path[96];
                snprintf(path, sizeof(path), "ux0:data/holyland/shot_9000_%d.raw", shots++);
                if (FILE *f = fopen(path, "wb")) {
                    fwrite(screens_[shown_].pixels, 1, size_t(SCREEN_STRIDE) * SCREEN_H * 4, f);
                    fclose(f);
                }
            }
            static const bool log = getenv("KF4_VITA_LOADING_LOG") != nullptr;
            static unsigned draws = 0;
            if (log && ++draws % 30 == 0) {
                fprintf(stderr, "[vita gs] the loading screen drawn %u times (%.2f s), brightness %d\n", draws, port_wall_seconds(), bright);
            }
            if (!idol_drawn_) {
                idol_drawn_ = true;
                fprintf(stderr, "[vita gs] vblank %llu: the loading screen first drawn\n", (unsigned long long)vblanks_);
            }
        }
        if (open_ >= 0) {
            end_scene();
        }
        if (between_on_) {
            show(screens_[shown_]);
        }
    }

    // A line two pixels wide down each side of the game's frame, in the blue of the menus' own (port_picture_edges)
    void edge_lines() {
        Setup s;
        s.draw = true;
        s.screen = open_;
        s.blend = SCE_GXM_COLOR_MASK_ALL;
        uint8_t *v = static_cast<uint8_t *>(take_prims(12 * PRIM_VERTEX, 16));
        if (!v || !apply(s, prim_program_, 0)) {
            return;
        }
        const float in = 1.0f - 4.0f / view_w_;
        const float x[4] = {-1.0f, -in, in, 1.0f};
        const int corner[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
        const uint8_t blue[4] = {uint8_t(110 * edges_ / 128), uint8_t(150 * edges_ / 128), uint8_t(190 * edges_ / 128), 255};
        uint8_t *at = v;
        for (int i = 0; i < 12; i++, at += PRIM_VERTEX) {
            const int *c = corner[i % 6];
            const float f[7] = {x[i / 6 * 2 + c[0]], c[1] ? 1.0f : -1.0f, 0.0f, 1.0f, 0, 0, 1};
            memcpy(at, f, sizeof(f));
            memcpy(at + 28, blue, 4);
        }
        stream(v);
        checked(draw_call(prim_indices_, 12), "sceGxmDraw (the picture's edges)");
    }

    // The frame's first row and first column. The GS takes a pixel's colour at its whole coordinates, so the game's
    // draws begin at 0, which is half a pixel of the GS's into the frame here; a Vita's pixel is smaller than the GS's
    // (726 across for 640, 544 down for 448 or 224), so the first one's middle is before that and nothing the game
    // draws covers it: it held whatever was last in the buffer's memory, a line of other frames' colours along the
    // top and the left of the picture. They are given the second row and the second column of the frame on the
    // screen (the frame before this one: a buffer cannot be read by its own scene), and black when there is none.
    // Not black always: a screen pass that reads the frame takes a little of the line into the pixels beside it.
    // The last column is given the last but one's in the same way: in some places nothing drawn reaches its middle (at
    // 960 across it held what was in memory, and a smaller size drawn larger mixed it into the column beside it).
    // (KF4_VITA_GS_EDGES=0: left as they are.)
    void edges() {
        static const bool on = !getenv("KF4_VITA_GS_EDGES") || atoi(getenv("KF4_VITA_GS_EDGES")) != 0;
        uint8_t *v = on && open_ >= 0 && open_ < SCREENS ? static_cast<uint8_t *>(take_prims(18 * PRIM_VERTEX, 16)) : nullptr;
        if (!v) {
            return;
        }
        const Screen &to = screens_[open_];
        // (a frame whose buffer still counts as the one shown, as one ended before its vblank does, or one at Frame Rate
        // 30: from the frame drawn before it, else the lines are black)
        // (the last one drawn into is this one when this is not its frame's first scene)
        const int before = shown_ != open_ ? shown_ : frame_last_ != open_ ? frame_last_ : frame_before_;
        const Screen *from = before >= 0 && before < SCREENS && before != open_ && screens_[before].pixels &&
                             screens_[before].stride == to.stride ? &screens_[before] : nullptr;
        // (in the view's clip space, as the bars: a pixel is 2 / view_w_ across and 2 / SCREEN_H down)
        const float px = 2.0f / view_w_, py = 2.0f / float(SCREEN_H);
        const float left = from ? from->vx : 0.0f, fvw = from ? from->vw : view_w_; // the view's first column, its width, in the other frame's pixels
        const float box[3][4] = {{-1.0f, 1.0f - py, 1.0f, 1.0f}, {-1.0f, -1.0f, -1.0f + px, 1.0f}, {1.0f - px, -1.0f, 1.0f, 1.0f}}; // x0 y0 x1 y1
        const int corner[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
        uint8_t *at = v;
        for (int side = 0; side < 3; side++) {
            for (int i = 0; i < 6; i++) {
                // (the row: the other frame's row 1, each column its own; the columns: its column 1 and its last but one,
                // each row its own)
                float u = side == 2 ? left + fvw - 1.5f : side ? left + 1.5f : left + (corner[i][0] ? fvw : 0.0f);
                float t = side ? (corner[i][1] ? 0.0f : float(from ? from->h : SCREEN_H)) : 1.5f;
                float f[7] = {box[side][corner[i][0] * 2], box[side][corner[i][1] * 2 + 1], 0.0f, 1.0f,
                              from ? u / float(from->stride) : 0.0f, from ? t / float(from->h) : 0.0f, 1.0f};
                memcpy(at, f, sizeof(f));
                if (from) {
                    memset(at + 28, 0x80, 4);
                } else {
                    const uint8_t black[4] = {0, 0, 0, 255};
                    memcpy(at + 28, black, 4);
                }
                at += PRIM_VERTEX;
            }
        }
        Setup s;
        s.draw = true;
        s.screen = open_;
        s.blend = SCE_GXM_COLOR_MASK_ALL;
        Bound b;
        if (from) {
            s.variant = F_TME | 1 * F_TFX | F_TCC | F_SURF;
            s.blend = blend_of(SCE_GXM_BLEND_FUNC_NONE, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_COLOR_MASK_ALL);
            b.texture = from->texture;
            sceGxmTextureSetMagFilter(&b.texture, SCE_GXM_TEXTURE_FILTER_POINT);
            sceGxmTextureSetMinFilter(&b.texture, SCE_GXM_TEXTURE_FILTER_POINT);
            sceGxmTextureSetUAddrMode(&b.texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
            sceGxmTextureSetVAddrMode(&b.texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
            s.texture = &b;
        }
        if (apply(s, prim_program_, 0)) {
            stream(v);
            checked(draw_call(prim_indices_, 18), "sceGxmDraw (the frame's first row and its outer columns)");
        }
        if (from) {
            texture_set_ = false; // (b is gone)
        }
    }

    // The stencil to 0 over the whole frame, in the scene that is open: a rectangle that writes nothing else
    void clear_stencil() {
        uint8_t *v = static_cast<uint8_t *>(take_prims(6 * PRIM_VERTEX, 16));
        FragmentProgram *f = fragment_program(0, blend_of(SCE_GXM_BLEND_FUNC_NONE, SCE_GXM_BLEND_FACTOR_ONE,
                                                          SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_COLOR_MASK_NONE), 0, ms_for(open_));
        if (!v || !f) {
            return;
        }
        const int corner[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
        for (int i = 0; i < 6; i++) {
            float q[7] = {corner[i][0] ? 2.0f : -2.0f, corner[i][1] ? 1.0f : -1.0f, 0.0f, 1.0f, 0, 0, 1};
            memcpy(v + i * PRIM_VERTEX, q, sizeof(q));
            memset(v + i * PRIM_VERTEX + 28, 0, 4);
        }
        sceGxmSetVertexProgram(context_, prim_program_.program);
        tape_2(T_VERTEX, prim_program_.program);
        sceGxmSetFragmentProgram(context_, f->program);
        tape_2(T_FRAGMENT, f->program);
        stencil_func(SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_ZERO, SCE_GXM_STENCIL_OP_ZERO, SCE_GXM_STENCIL_OP_ZERO);
        depth(SCE_GXM_DEPTH_FUNC_ALWAYS, false);
        stream(v);
        checked(draw_call(prim_indices_, 6),
                "sceGxmDraw (the stencil's clear)");
        // (the scene's state is no longer what the last draw set)
        last_vertex_ = nullptr;
        last_fragment_ = nullptr;
        last_z_ = 0xFFFFFFFFu;
        last_stencil_ = 0xFF;
        fragment_uniforms_ = false;
        vertex_uniforms_ = false;
        counts_.stencil_clears++;
    }

    // ---- From the registers to a draw's state -----------------------------------------------------------
    static uint32_t blend_of(uint32_t func, uint32_t src, uint32_t dst, uint32_t mask) {
        return mask | func << 4 | src << 8 | dst << 12;
    }

    // The GS's blend (A - B) C + D as the chip's: the source's and the frame's coefficients, each 0, 1, c, -c, 1 - c
    // or 1 + c (drawn as 1). c is the source's alpha, or FIX in its place (AFIX), or the frame's (the King's Map's second
    // picture, over the map only where the first left its alpha)
    static uint32_t gs_blend(uint64_t alpha, uint32_t mask) {
        const bool ad = bits(alpha, 4, 2) == 1;
        const uint32_t by_c = ad ? SCE_GXM_BLEND_FACTOR_DST_ALPHA : SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
        const uint32_t less_c = ad ? SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_ALPHA : SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        uint32_t a = bits(alpha, 0, 2), b = bits(alpha, 2, 2), d = bits(alpha, 6, 2);
        int ks_c = (a == 0) - (b == 0), ks_1 = d == 0; // (the source's: of c, and of 1)
        int kd_c = (a == 1) - (b == 1), kd_1 = d == 1;
        auto factor = [by_c, less_c](int c, int one) -> uint32_t {
            if (c == 0) {
                return one ? SCE_GXM_BLEND_FACTOR_ONE : SCE_GXM_BLEND_FACTOR_ZERO;
            }
            if (c > 0) {
                return one ? uint32_t(SCE_GXM_BLEND_FACTOR_ONE) : by_c;
            }
            return one ? less_c : by_c;
        };
        uint32_t func = SCE_GXM_BLEND_FUNC_ADD;
        if (ks_c < 0 && !ks_1) {
            func = SCE_GXM_BLEND_FUNC_REVERSE_SUBTRACT; // the frame's less the source's
        } else if (kd_c < 0 && !kd_1) {
            func = SCE_GXM_BLEND_FUNC_SUBTRACT;
        }
        return blend_of(func, factor(ks_c, ks_1), factor(kd_c, kd_1), mask);
    }

    // A mod's finer picture that is in a block of its own (port/platform/signs.c's chip_block), read by the chip where it is:
    // null for one in the C heap, which is copied
    const void *finer_mapped(const uint32_t *picture, uint32_t bytes) {
        auto known = finer_blocks_.find(picture);
        if (known == finer_blocks_.end()) {
            void *base = nullptr;
            const SceUID block = sceKernelFindMemBlockByAddr(picture, bytes);
            const bool own = block >= 0 && sceKernelGetMemBlockBase(block, &base) >= 0 && base == picture;
            const int err = own ? sceGxmMapMemory(base, (bytes + 4095) & ~4095u, SCE_GXM_MEMORY_ATTRIB_READ) : -1;
            if (own && err < 0) {
                fprintf(stderr, "[vita gs] a finer picture's block not mapped (0x%08x)\n", unsigned(err));
            }
            known = finer_blocks_.emplace(picture, err >= 0).first;
        }
        return known->second ? picture : nullptr;
    }

    // The texture TEX0 and its registers name, kept in the chip's memory; null when it is not all uploads'
    const Bound *bind(const GsRegisterFile &r, uint32_t c, uint32_t cols, uint32_t rows) {
        Stage stage(ST_BIND);
        uint64_t tex0 = r.reg[gs_reg::tex0_1 + c], tex1 = r.reg[gs_reg::tex1_1 + c], clamp = r.reg[gs_reg::clamp_1 + c];
        uint64_t texa = r.reg[gs_reg::texa];
        uint32_t psm = bits(tex0, 20, 6);
        uint32_t tw = 1u << std::min(bits(tex0, 26, 4), 10u), th = 1u << std::min(bits(tex0, 30, 4), 10u);
        uint32_t wms = bits(clamp, 0, 2), wmt = bits(clamp, 2, 2);
        if (wms == 0 || wms == 3 || cols == 0 || cols > tw) {
            cols = tw;
        }
        if (wmt == 0 || wmt == 3 || rows == 0 || rows > th) {
            rows = th;
        }
        // (what is read of TEX0: all but TCC, TFX and CLD; of TEX1 the filters, four bits put where those three were, and
        // the two hashed before CLAMP is put in: laid over TBP's own bits, a texture and the one 256 blocks from it that
        // is filtered with mipmaps were one)
        const uint64_t filters = (tex1 & 0xE0) << 56 | (tex1 & 0x100) << 26;
        uint64_t key = mix(mix(mix(mix(mix(0, (tex0 & ~(uint64_t(7) << 34 | uint64_t(7) << 61)) | filters), clamp), texa),
                               uint64_t(cols) << 16 | rows),
                           indexed_psm(psm) ? clut_id_ : 0);
        Bound *found = bound_recent_.find(key);
        if (!found) {
            found = &bound_[key];
            bound_recent_.put(key, found);
        }
        Bound &b = *found;
        b.used = uint32_t(counts_.scenes);
        if (b.epoch == owners_.epoch()) {
            return b.ok ? &b : nullptr;
        }
        // (uploads since: the texture by what its blocks and its palette's hold now)
        PORT_STAGE(ST_BIND_SIG);
        bool indexed_format = indexed_psm(psm);
        uint64_t sig = 0;
        if (!indexed_format || (clut_id_ & 1)) {
            if (!by_place_ || !b.rect || b.rect_generation != owners_.generation()) {
                b.rect = &rect_blocks(bits(tex0, 0, 14), bits(tex0, 14, 6), psm, 0, 0, cols, rows);
                b.rect_generation = owners_.generation();
            }
            sig = signature(*b.rect);
        }
        uint64_t content = sig ? mix(key, sig) : 0;
        if (content) {
            if (by_place_ && b.content == content) { // (its blocks hold what they did: it is as it was left)
                b.epoch = owners_.epoch();
                counts_.bind_fast++;
                return b.ok ? &b : nullptr;
            }
            auto found = by_content_.find(content);
            if (found != by_content_.end()) {
                b = found->second;
                b.epoch = owners_.epoch();
                b.used = uint32_t(counts_.scenes);
                counts_.bind_fast++;
                return b.ok ? &b : nullptr;
            }
        }
        b.epoch = owners_.epoch();
        b.ok = false;
        b.content = 0;
        counts_.bind_misses++;
        ClutColours colours;
        PaletteEntries thin; // (the palette's entries with an alpha under 0x80, the GS's 1)
        if (indexed_format) {
            flush_clut();
            colours = store_.clut_colours(tex0, texa);
            for (uint32_t i = 0, n = psm == 0x13 || psm == 0x1B ? 256 : 16; i < n; i++) {
                if (colours.rgba[i] >> 24 < 0x80) {
                    thin.add(i);
                }
            }
        }
        if (straight_) {
            bool full = false;
            if (Texels *made = texels_straight(tex0, texa, cols, rows, thin, full)) {
                return bound(b, *made, tex0, tex1, clamp, colours, thin, content);
            }
            if (full) {
                reset_wanted_ = true;
                b.epoch = 0;
                return nullptr;
            }
            if (ahead_only_) {
                // (one the store would have to make: given a whole pack of a map for it, 33 ms in a frame, for a sheet with
                // a moving part that no draw asked for as it then was. Made when it is drawn)
                b.epoch = 0;
                counts_.textures_ahead_left++;
                return nullptr;
            }
        }
        flush_uploads();
        if (log_scene_ && counts_.scenes >= log_scene_ && log_lines_ < 400) {
            log_lines_++;
            fprintf(stderr, "[vita gs] scene %llu texture: TBP 0x%x TBW %u PSM 0x%x %ux%u CBP 0x%x CSA %u, uploads so far %llu\n",
                    (unsigned long long)counts_.scenes, bits(tex0, 0, 14), bits(tex0, 14, 6), psm, tw, th, bits(tex0, 37, 14),
                    bits(tex0, 56, 5), (unsigned long long)owners_.epoch());
        }
        TextureRegs regs = {tex0, tex1 & ~uint64_t(7 << 2) /* (no mipmaps yet) */, 0, 0, clamp};
        PORT_STAGE(ST_DECODE);
        TextureAnswer a = store_.resolve(regs, cols, rows);
        PORT_STAGE(ST_KEEP);
        if (a.source != TextureSource::FromUploads || !a.texture) {
            if (log_scene_ && counts_.scenes >= log_scene_ && log_lines_ < 400) {
                fprintf(stderr, "[vita gs] (not from the uploads: source %d, %s)\n", int(a.source), a.texture ? "a texture" : "no texture");
            }
            if (content) {
                b.content = content;
                by_content_[content] = b;
            }
            return nullptr;
        }
        const DecodedTexture &t = *a.texture;
        bool indexed = t.kind == TexelKind::Index8;
        bool ct24 = psm == 0x01 || psm == 0x31, ct16 = psm == 0x02 || psm == 0x0A || psm == 0x32 || psm == 0x3A;
        uint64_t texels_key = mix(a.key.hash(), !indexed && (ct24 || ct16) ? (texa | 1ull << 63) : uint64_t(psm) << 40);
        auto it = texels_.find(texels_key);
        const uint32_t *finer = nullptr;
        uint32_t finer_scale = 1;
        const uint32_t tw0 = t.level_width(0), th0 = t.level_height(0);
        if (it == texels_.end() && ((tw0 == 128 && th0 == 64 && (indexed || psm == 0x00)) || (tw0 == 512 && th0 == 512 && indexed)) &&
            port_buttons_finer(indexed ? static_cast<const void *>(t.indices.data()) : t.rgba.data(), indexed ? 1 : 4, tw0, th0,
                               &finer, &finer_scale)) {
            // (the controller's buttons' sheet as a mod draws it, finer: port/include/port/signs.h)
            Texels kept;
            if (finer_texels(finer, finer_scale, tw0, th0, kept)) {
                it = texels_.emplace(texels_key, kept).first;
            }
        }
        if (it == texels_.end()) {
            uint32_t w = t.level_width(0), h = t.level_height(0), stride = (w + 7u) & ~7u;
            uint32_t unit = indexed ? 1 : 4;
            uint8_t *data = static_cast<uint8_t *>(textures_arena_.take(stride * h * unit, 16));
            if (log_targets_ && stride * h * unit >= 65536) {
                fprintf(stderr, "[vita gs] vblank %llu: a texture of %u KB: TBP 0x%x TBW %u PSM 0x%x %ux%u, read %ux%u, CLAMP 0x%llx; "
                        "%.1f MB kept\n", (unsigned long long)vblanks_, stride * h * unit / 1024, bits(tex0, 0, 14), bits(tex0, 14, 6),
                        psm, tw, th, cols, rows, (unsigned long long)clamp, double(textures_arena_.used) / 1048576.0);
            }
            if (!data) {
                reset_wanted_ = true;
                b.epoch = 0;
                return nullptr;
            }
            if (indexed) {
                for (uint32_t y = 0; y < h; y++) {
                    copy_to_chip(data + size_t(y) * stride, t.indices.data() + size_t(y) * w, w);
                }
            } else {
                std::vector<uint32_t> coloured;
                const uint32_t *src = t.rgba.data();
                if (ct24 || ct16) {
                    coloured = colour_texels(t, psm, ClutColours(), texa);
                    src = coloured.data();
                }
                for (uint32_t y = 0; y < h; y++) {
                    copy_to_chip(data + size_t(y) * stride * 4, reinterpret_cast<const uint8_t *>(src + size_t(y) * w), size_t(w) * 4);
                }
            }
            SceGxmTexture made;
            int err = sceGxmTextureInitLinear(
                &made, data, indexed ? SCE_GXM_TEXTURE_FORMAT_P8_ABGR : SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, w, h, 1);
            if (err < 0) {
                fprintf(stderr, "[vita gs] a texture of %ux%u not made: 0x%08x\n", w, h, unsigned(err));
                return nullptr;
            }
            Texels kept;
            kept.texture = made;
            kept.data = data;
            kept.bytes = stride * h * unit;
            kept.w = w;
            kept.h = h;
            kept.indexed = indexed;
            if (indexed) {
                uint8_t seen[256] = {0};
                for (const uint8_t *i = t.indices.data(), *end = i + size_t(w) * h; i != end; i++) {
                    seen[*i] = 1;
                }
                for (uint32_t i = 0; i < 256; i++) {
                    (seen[i] ? kept.used : kept.unused).add(i);
                }
            } else {
                const uint32_t *i = t.rgba.data();
                kept.soft = ct24 || ct16 || std::any_of(i, i + size_t(w) * h, [](uint32_t c) { return c >> 24 < 0x80; });
            }
            it = texels_.emplace(texels_key, kept).first;
            counts_.textures++;
            counts_.texture_bytes += stride * h * unit;
        }
        return bound(b, it->second, tex0, tex1, clamp, colours, thin, content);
    }


    // A mod's finer picture of a texture of w by h texels as the chip's texture
    bool finer_texels(const uint32_t *finer, uint32_t scale, uint32_t w, uint32_t h, Texels &kept) {
        const uint32_t bytes = w * scale * h * scale * 4;
        const void *data = finer_mapped(finer, bytes);
        kept.data = nullptr;
        if (uint8_t *copy = data ? nullptr : static_cast<uint8_t *>(textures_arena_.take(bytes, 16))) {
            copy_to_chip(copy, reinterpret_cast<const uint8_t *>(finer), bytes);
            data = kept.data = copy;
            kept.bytes = bytes;
        }
        SceGxmTexture made;
        if (!data || sceGxmTextureInitLinear(&made, data, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, w * scale, h * scale, 1) < 0) {
            return false;
        }
        kept.texture = made;
        kept.w = w;
        kept.h = h;
        kept.finer = true;
        counts_.textures++;
        counts_.texture_bytes += bytes;
        return true;
    }

    // The texture's texels in the chip's memory, written there straight from the uploads they are in, the store given
    // nothing for them (port/gs/shared/straight_texels.h); kept by what its blocks hold. thin: its palette's entries of
    // which it is to be known whether a texel uses one. Null: not one that can be read so, the store's then; or no room
    // (full). KF4_VITA_STRAIGHT=0: never, as it was
    Texels *texels_straight(uint64_t tex0, uint64_t texa, uint32_t cols, uint32_t rows, const PaletteEntries &thin, bool &full) {
        const uint32_t psm = bits(tex0, 20, 6), tbw = bits(tex0, 14, 6);
        const uint32_t w = 1u << std::min(bits(tex0, 26, 4), 10u), h = 1u << std::min(bits(tex0, 30, 4), 10u);
        const bool indexed = psm == 0x13 || psm == 0x14;
        const uint32_t page_w = indexed ? 128 : 64, page_h = psm == 0x14 ? 128 : psm == 0x13 ? 64 : 32;
        if ((!indexed && psm > 0x01) || tbw == 0 || (cols + page_w - 1) / page_w * page_w < w || (rows + page_h - 1) / page_h * page_h < h) {
            return nullptr; // (the store's answer to a texture read in part is only that part, in whole pages)
        }
        BlockOwners::Rect &at = rect_blocks(bits(tex0, 0, 14), tbw, psm, 0, 0, w, h);
        const uint64_t key = mix(mix(mix(0x57A16B7, tex0 & ((uint64_t(1) << 34) - 1)), signature(at)), psm == 0x01 ? texa | 1ull << 63 : 0);
        auto it = texels_.find(key);
        StraightTexels::Look look;
        if (it != texels_.end()) {
            Texels &kept = it->second;
            look.entries = thin.but(kept.unused);
            if (!indexed || kept.finer || thin.meets(kept.used) || !look.entries.any()) {
                return &kept;
            }
            // (another palette, with other entries that are seen through: looked at for those)
            Stage stage(ST_DECODE);
            if (!owners_.uploads_of(at, texels_from_) || !straight_texels_.plan(psm, w, h, at.at, texels_from_)) {
                counts_.straight_not++;
                return nullptr;
            }
            straight_texels_.look(look);
            looked(kept, look);
            counts_.straight_looks++;
            return &kept;
        }
        static const bool log = getenv("KF4_DECODE_LOG") != nullptr;
        const uint64_t began = log ? now_us() : 0;
        Stage stage(ST_DECODE);
        if (!owners_.uploads_of(at, texels_from_) || !straight_texels_.plan(psm, w, h, at.at, texels_from_)) {
            counts_.straight_not++;
            if (log) {
                fprintf(stderr, "[decode] not straight from the uploads: PSM 0x%x %ux%u TBP 0x%x TBW %u\n", psm, w, h, bits(tex0, 0, 14), tbw);
            }
            return nullptr;
        }
        Texels kept;
        if (finer_straight(psm, w, h, kept)) {
            it = texels_.emplace(key, kept).first;
        } else {
            PORT_STAGE(ST_KEEP);
            const uint32_t stride = ((w + 7u) & ~7u) * (indexed ? 1 : 4);
            uint8_t *data = static_cast<uint8_t *>(textures_arena_.take(stride * h, 16));
            if (!data) {
                full = true;
                return nullptr;
            }
            SceGxmTexture made;
            const int err = sceGxmTextureInitLinear(
                &made, data, indexed ? SCE_GXM_TEXTURE_FORMAT_P8_ABGR : SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, w, h, 1);
            if (err < 0) {
                fprintf(stderr, "[vita gs] a texture of %ux%u not made: 0x%08x\n", w, h, unsigned(err));
                return nullptr;
            }
            kept.texture = made;
            kept.data = data;
            kept.bytes = stride * h;
            kept.w = w;
            kept.h = h;
            kept.indexed = indexed;
            look.entries = thin;
            const bool ask = indexed ? thin.any() : psm == 0x00;
            straight_texels_.write(data, stride, texa, ask ? &look : nullptr);
            if (indexed) {
                looked(kept, look);
            } else {
                kept.soft = psm == 0x01 || look.met >= 0;
            }
            it = texels_.emplace(key, kept).first;
            counts_.textures++;
            counts_.texture_bytes += stride * h;
        }
        counts_.straight++;
        if (log) {
            fprintf(stderr, "[decode] %.2f ms: PSM 0x%x %ux%u TBP 0x%x TBW %u straight to the chip%s from", double(now_us() - began) / 1000.0,
                    psm, w, h, bits(tex0, 0, 14), tbw, kept.finer ? " (a mod's finer picture)" : "");
            for (const BlockUploads::Upload &u : texels_from_.uploads) {
                fprintf(stderr, " [PSM 0x%x DBP 0x%x DBW %u at %u,%u %ux%u]", bits(u.regs.bitbltbuf, 56, 6), bits(u.regs.bitbltbuf, 32, 14),
                        bits(u.regs.bitbltbuf, 48, 6), bits(u.regs.trxpos, 32, 11), bits(u.regs.trxpos, 48, 11), bits(u.regs.trxreg, 0, 12),
                        bits(u.regs.trxreg, 32, 12));
            }
            fprintf(stderr, "\n");
        }
        return &it->second;
    }

    // What a look at some of the palette's entries said of the texels: one is used, or none of them is
    static void looked(Texels &t, const StraightTexels::Look &look) {
        if (look.met >= 0) {
            t.used.add(uint32_t(look.met));
        } else {
            t.unused.add(look.entries);
        }
    }

    // The planned texture as a mod draws it, finer (port/include/port/signs.h): the controller's buttons' sheet, and the
    // menus' hints. port_buttons_finer knows them by a hash of a byte at a time, a multiply of 64 bits for each of a
    // quarter of a million, and it was asked of the letters' sheet too, mod or none. Here nothing is asked when no mod has
    // the picture, and the North American disc's hints are known by a hash that takes 64 bytes at a time. Another of 8
    // bits and blank at its top (the European disc's) is asked about as before
    bool finer_straight(uint32_t psm, uint32_t w, uint32_t h, Texels &kept) {
        const bool hints = w == 512 && h == 512 && psm == 0x13;
        if (!(hints || (w == 128 && h == 64 && psm != 0x01)) || !port_buttons_any(w, h) || (hints && straight_texels_.begins_mixed(256))) {
            return false;
        }
        const uint32_t *finer = nullptr;
        uint32_t scale = 1;
        if (hints && straight_texels_.picture_hash() == HINTS_PICTURE) {
            return port_buttons_finer_known(HINTS_FNV, w, h, &finer, &scale) && finer_texels(finer, scale, w, h, kept);
        }
        const uint32_t unit = psm == 0x00 ? 4 : 1;
        std::vector<uint32_t> texels(size_t(w) * h * unit / 4);
        straight_texels_.write(reinterpret_cast<uint8_t *>(texels.data()), size_t(w) * unit, 0);
        return port_buttons_finer(texels.data(), unit, w, h, &finer, &scale) && finer_texels(finer, scale, w, h, kept);
    }
    // the North American disc's hints: StraightTexels::picture_hash's (were that another, port_buttons_finer is asked),
    // and the FNV-1a signs.c lists it by
    static constexpr uint64_t HINTS_PICTURE = 0x316da1ec807a019cull, HINTS_FNV = 0x09a9bef688af7d86ull;

    // The texture made of the texels, a palette and the registers' ways to read them
    const Bound *bound(Bound &b, const Texels &t, uint64_t tex0, uint64_t tex1, uint64_t clamp, const ClutColours &colours,
                       const PaletteEntries &thin, uint64_t content) {
        const uint32_t tw = 1u << std::min(bits(tex0, 26, 4), 10u), th = 1u << std::min(bits(tex0, 30, 4), 10u);
        const uint32_t wms = bits(clamp, 0, 2), wmt = bits(clamp, 2, 2);
        b.texture = t.texture;
        b.soft = t.soft;
        b.from = &t;
        b.palette = nullptr;
        b.used = t.drawn = uint32_t(counts_.scenes);
        if (t.indexed) {
            b.soft = thin.meets(t.used);
            uint64_t ph = hash_words(colours.rgba.data(), 256);
            auto pal = palettes_.find(ph);
            if (pal == palettes_.end()) {
                void *p = textures_arena_.take(1024, SCE_GXM_PALETTE_ALIGNMENT);
                if (!p) {
                    reset_wanted_ = true;
                    b.epoch = 0;
                    return nullptr;
                }
                memcpy(p, colours.rgba.data(), 1024);
                pal = palettes_.emplace(ph, KeptPalette{p, 0}).first;
                counts_.palettes++;
            }
            sceGxmTextureSetPalette(&b.texture, pal->second.at);
            pal->second.drawn = uint32_t(counts_.scenes);
            b.palette = &pal->second;
        }
        bool mag = bits(tex1, 5, 1) != 0;
        uint32_t mmin = bits(tex1, 6, 3);
        bool min = mmin == 1 || mmin >= 4;
        if (t.finer) { // (its texels are finer than the screen's pixels: read between them)
            mag = min = true;
        }
        sceGxmTextureSetMagFilter(&b.texture, mag ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetMinFilter(&b.texture, min ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
        bool whole = t.w == tw && t.h == th;
        sceGxmTextureSetUAddrMode(&b.texture, (wms == 0 || wms == 3) && whole ? SCE_GXM_TEXTURE_ADDR_REPEAT
                                                                             : SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(&b.texture, (wmt == 0 || wmt == 3) && whole ? SCE_GXM_TEXTURE_ADDR_REPEAT
                                                                             : SCE_GXM_TEXTURE_ADDR_CLAMP);
        b.w = float(t.w);
        b.h = float(t.h);
        b.ux = 1.0f / b.w;
        b.uy = 1.0f / b.h;
        b.sx = float(tw) / b.w;
        b.sy = float(th) / b.h;
        b.ok = true;
        if (content) {
            b.content = content;
            by_content_[content] = b;
        }
        return &b;
    }

    // The lines of the game's frame, from a draw into a screen. The game says how its frame is to be read (448 lines,
    // or the menus' fields of 224) with the display's registers, which it writes when it shows a frame: after drawing
    // it. So the first frames of a menu were drawn as the top half of a frame of 448 lines, and the game's frame put
    // back when the menu closes as a frame of 224, its top half over the whole screen, for a vblank or two each. The
    // draws say it first: one into the game's second buffer (FBP 140) or cut to more rows than a field has is a
    // frame's; one into the fields' second buffer (FBP 70) is a field's, and so is the first thing a menu draws
    // into a screen: the frame it grabbed (a buffer of its own, as wide as a frame), cut to a field's rows.
    void frame_lines_of(const GsRegisterFile &r, uint32_t c, uint32_t prim) {
        static const bool on = !getenv("KF4_VITA_GS_LINES") || atoi(getenv("KF4_VITA_GS_LINES")) != 0; // (0: the display's only)
        if (!on) {
            return;
        }
        const uint64_t frame = r.reg[gs_reg::frame_1 + c], sc = r.reg[gs_reg::scissor_1 + c];
        const uint32_t fbp = bits(frame, 0, 9), bottom = bits(sc, 48, 11);
        float lines = lines_;
        if (lines_ < GS_H) {
            if (fbp == 140 || bottom >= 256) {
                lines = GS_H;
            }
        } else if (fbp == 70) {
            lines = GS_H / 2.0f;
        } else if (bottom <= 224 && bits(prim, 4, 1)) {
            const uint64_t tex0 = r.reg[gs_reg::tex0_1 + c];
            uint32_t down = 0;
            const int from = source_surface(bits(tex0, 0, 14), bits(tex0, 14, 6), down);
            if (from >= SCREENS && from < SNAPSHOT && !small_target(from) && screens_[from].fbw == 10) {
                lines = GS_H / 2.0f;
            }
        }
        if (lines != lines_) {
            lines_ = lines;
            counts_.lines_from_draws++;
        }
    }

    // A draw's state from the registers and the PRIM in effect. fog_w: the fog made from w (the native draws')
    void make_setup(const GsRegisterFile &r, uint32_t prim, bool fog_w, uint32_t cols, uint32_t rows, Setup &s) {
        uint32_t c = bits(prim, 9, 1);
        uint64_t frame = r.reg[gs_reg::frame_1 + c], zbuf = r.reg[gs_reg::zbuf_1 + c], test = r.reg[gs_reg::test_1 + c];
        bool self_read = false;
        s = Setup();
        {
            Stage stage(ST_SURFACE);
            s.screen = surface_of(r, c);
        }
        if (s.screen >= 0 && s.screen < SCREENS) {
            frame_lines_of(r, c, prim);
        }
        if (s.screen >= 0) {
            s.gw = screens_[s.screen].gw;
            s.gh = s.screen < SCREENS ? lines_ : screens_[s.screen].gh;
        }
        if (s.screen < 0) {
            counts_.other_target++;
            counts_.targets_left[bits(frame, 0, 9)]++;
            if (log_targets_) {
                uint64_t sc = r.reg[gs_reg::scissor_1 + c], tex0 = r.reg[gs_reg::tex0_1 + c];
                note_once(mix(mix(mix(frame, sc), bits(prim, 4, 1) ? tex0 & 0xFFFFFFFFFull : 0), prim & 0x7F8),
                          "draw into FBP %u (blocks 0x%x) FBW %u PSM 0x%x FBMSK %08x, scissor %u-%u x %u-%u, ZBP %u ZPSM %u ZMSK %u, "
                          "TEST 0x%x, PRIM 0x%x, TBP 0x%x TBW %u PSM 0x%x %ux%u, ALPHA 0x%llx",
                          bits(frame, 0, 9), bits(frame, 0, 9) * 32, bits(frame, 16, 6), bits(frame, 24, 6),
                          unsigned(frame >> 32), bits(sc, 0, 11), bits(sc, 16, 11), bits(sc, 32, 11), bits(sc, 48, 11),
                          bits(zbuf, 0, 9), bits(zbuf, 24, 4), bits(zbuf, 32, 1), unsigned(test), prim, bits(tex0, 0, 14),
                          bits(tex0, 14, 6), bits(tex0, 20, 6), 1u << bits(tex0, 26, 4), 1u << bits(tex0, 30, 4),
                          (unsigned long long)r.reg[gs_reg::alpha_1 + c]);
            }
            return;
        }
        uint32_t zpsm = bits(zbuf, 24, 4);
        s.zmax = zpsm == 0 ? 4294967295.0f : zpsm == 1 ? 16777215.0f : 65535.0f;
        uint64_t offset = r.reg[gs_reg::xyoffset_1 + c];
        s.ofx = float(bits(offset, 0, 16)) / 16.0f;
        s.ofy = float(bits(offset, 32, 16)) / 16.0f;
        // A screen the game draws as fields (the title, the menus: 224 lines, every other one drawn half a line
        // higher for the TV's lower field, sceGsSetHalfOffset): shown one after the other here, every other picture
        // was 1.2 of the Vita's lines higher and the menus shook. Both are drawn at the upper field's place: they
        // are the same picture then, and each has the Vita's own lines. (KF4_VITA_GS_FIELDS=1: as the game places them)
        if (steady_fields_ && s.screen < SCREENS && lines_ < GS_H) {
            s.ofy = floorf(s.ofy);
        }
        // the depth test and the alpha test
        bool zmsk = bits(zbuf, 32, 1) != 0;
        uint32_t ztst = bits(test, 16, 1) ? bits(test, 17, 2) : 1;
        if (ztst == 0) {
            counts_.never++;
            return;
        }
        s.zfunc = ztst == 1 ? SCE_GXM_DEPTH_FUNC_ALWAYS : ztst == 2 ? SCE_GXM_DEPTH_FUNC_GREATER_EQUAL : SCE_GXM_DEPTH_FUNC_GREATER;
        s.zwrite = !zmsk;
        // DATE: the game tests the frame's alpha only for the creatures' shadows (Entity_DrawPoolModels: the frame's
        // alpha cleared, then each shadow drawn where its top bit is 0 and setting it, FBA, so that a pixel is
        // darkened once). The stencil stands for that bit: cleared when a run of such draws starts (apply).
        if (bits(test, 14, 1)) {
            s.stencil = bits(test, 15, 1) ? 3 : (r.reg[gs_reg::fba_1 + c] & 1) ? 1 : 2;
        } else if (r.reg[gs_reg::fba_1 + c] & 1) {
            // (the HUD's MP bar: its shape drawn with FBA where its alpha is under the MP's share, then its colour
            // drawn with DATE where the top bit is 1. Without this the colour's test found no pixel and the bar
            // was never seen)
            s.stencil = 4;
        }
        uint32_t fbmsk = uint32_t(frame >> 32);
        uint32_t mask = ((fbmsk & 0xFF) == 0xFF ? 0 : SCE_GXM_COLOR_MASK_R) | ((fbmsk & 0xFF00) == 0xFF00 ? 0 : SCE_GXM_COLOR_MASK_G) |
                        ((fbmsk & 0xFF0000) == 0xFF0000 ? 0 : SCE_GXM_COLOR_MASK_B) |
                        ((fbmsk & 0xFF000000u) == 0xFF000000u ? 0 : SCE_GXM_COLOR_MASK_A);
        if (bits(test, 0, 1)) {
            uint32_t atst = bits(test, 1, 3), afail = bits(test, 12, 2);
            float ref = float(bits(test, 4, 8));
            if (atst == 0) { // (never passes: what failing writes)
                if (afail == 0) {
                    counts_.never++;
                    return;
                }
                if (afail == 2) {
                    mask = 0;
                } else {
                    s.zwrite = false;
                }
            } else if (atst != 1) {
                if (afail == 0) {
                    s.variant |= F_AT;
                    s.alpha[1] = atst >= 5 ? 1.0f : -1.0f;
                    // LESS, LEQUAL, GEQUAL, GREATER: the alpha against a threshold between two values
                    s.alpha[0] = (atst == 2 || atst == 5 ? ref - 0.5f : ref + 0.5f) / 255.0f;
                    if (atst == 4 || atst == 7) {
                        counts_.alpha_tests_other++;
                        s.variant &= ~uint32_t(F_AT);
                    }
                } else if (afail != 2) {
                    s.zwrite = false; // (the failing pixels' colour without their depth: the passing ones' depth is lost)
                    counts_.alpha_tests_other++;
                }
            }
        }
        if (mask == 0 && !s.zwrite) {
            counts_.never++;
            return;
        }
        s.blend = blend_of(SCE_GXM_BLEND_FUNC_NONE, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, mask);
        if (bits(prim, 6, 1)) {
            uint64_t alpha = r.reg[gs_reg::alpha_1 + c];
            s.blend = gs_blend(alpha, mask);
            if (bits(alpha, 4, 2) == 2) { // (FIX)
                s.variant |= F_AFIX;
                s.alpha[2] = std::min(float(bits(alpha, 32, 8)) / 128.0f, 1.0f);
            }
        }
        if (bits(prim, 5, 1)) {
            uint64_t fogcol = r.reg[gs_reg::fogcol];
            s.variant |= fog_w ? F_FOG * 2 : F_FOG;
            s.fogcol[0] = float(bits(fogcol, 0, 8)) / 255.0f;
            s.fogcol[1] = float(bits(fogcol, 8, 8)) / 255.0f;
            s.fogcol[2] = float(bits(fogcol, 16, 8)) / 255.0f;
        }
        if (bits(prim, 4, 1)) {
            uint64_t tex0 = r.reg[gs_reg::tex0_1 + c];
            // (a buffer the game drew into, read as a texture: a scrolling texture's, the reflection, a frame's copy,
            // a frame. One read by a draw into itself: a copy of it, made when the first such draw of a row is met)
            uint32_t down = 0;
            int from = source_surface(bits(tex0, 0, 14), bits(tex0, 14, 6), down);
            if (from >= 0 && from != s.screen && open_ != from && !small_target(from) && has_held(from)) {
                // (what is kept for the source is part of it. The menus grab the frame into a buffer of their own
                // as the first thing they draw, while no scene is open, and draw it as their backdrop next: the
                // grab was kept for a scene that never began, and the backdrop was black. A small buffer's stay
                // kept: the frame's draws read what it held a frame before.)
                if (open_ >= 0) {
                    end_scene();
                }
                begin_scene(from);
                end_scene();
            }
            if (from >= 0 && from == s.screen) {
                if (!(snapshot_valid_ && snapshot_of_ == from)) {
                    if (!screens_[SNAPSHOT].pixels && (surfaces_failed_ || !make_screen_pixels(screens_[SNAPSHOT]))) {
                        surfaces_failed_ = true;
                        counts_.frame_source++;
                        return;
                    }
                    Screen &snap = screens_[SNAPSHOT];
                    resize(snap, from < SCREENS ? screens_[from].size : 0); // (a copy of a frame of a smaller size: as small)
                    snap.gw = screens_[from].gw;
                    snap.gh = screens_[from].gh;
                    copy_surface(from, SNAPSHOT);
                    snapshot_valid_ = true;
                    snapshot_of_ = from;
                    counts_.snapshots++;
                }
                screens_[SNAPSHOT].gh = screens_[from].gh;
                from = SNAPSHOT;
                self_read = true;
            }
            if (from >= 0) {
                s.texture = surface_bind(from, r, c, down);
                s.variant |= F_SURF;
                counts_.surface_reads++;
                screens_[from].frame_read |= s.screen < SCREENS;
            } else {
                s.texture = bind(r, c, cols, rows);
            }
            if (!s.texture) {
                counts_.no_texture++;
                return;
            }
            s.variant |= F_TME | bits(tex0, 35, 2) * F_TFX | bits(tex0, 34, 1) * F_TCC;
        }
        s.draw = true;
        if (snapshot_valid_ && snapshot_of_ == s.screen && !self_read) {
            snapshot_valid_ = false; // (the frame is no longer what its copy holds)
        }
        // (KF4_VITA_GS_FORCE, to find what hides a draw: 1 no blend, 2 no texture, 4 no depth test, 8 no alpha test)
        static const int force = getenv("KF4_VITA_GS_FORCE") ? atoi(getenv("KF4_VITA_GS_FORCE")) : 0;
        if (force & 1) {
            s.blend = blend_of(SCE_GXM_BLEND_FUNC_NONE, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_COLOR_MASK_ALL);
        }
        if (force & 2) {
            s.variant &= ~uint32_t(F_TME | 3 * F_TFX | F_TCC);
            s.texture = nullptr;
        }
        if (force & 4) {
            s.zfunc = SCE_GXM_DEPTH_FUNC_ALWAYS;
        }
        if (force & 8) {
            s.variant &= ~uint32_t(F_AT);
        }
    }

    // A run of a map's mesh that is blended into the frame by its alpha, source over (the game leaves the GS's blend on
    // for the world's walls), when every vertex of it has alpha 0x80 or more, the GS's 1, and the texture's alpha is
    // not used: each pixel is the source's alone, and the set-up is that with no blend, and with no alpha test where
    // that alpha passes it. The pixels are the same; the chip, which with a blend draws every pixel of every
    // triangle in turn, draws only those not hidden behind a nearer one (4.5 of the 10 ms of a view of map 9's
    // picture). KF4_VITA_SOLID=0: as the game has it.
    const Setup &solid_of(const Setup &s, const Run &run, Setup &made) {
        constexpr uint32_t over = SCE_GXM_BLEND_FUNC_ADD << 4 | SCE_GXM_BLEND_FACTOR_SRC_ALPHA << 8 |
                                  SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA << 12;
        if (!s.draw || (s.blend & ~0xFu) != over || (s.variant & F_AFIX) || ((s.variant & F_TME) && (s.variant & F_TCC))) {
            return s;
        }
        if (s.variant & F_AT) {
            // (the test is of alpha against a threshold half way between two values: sure for all the run's)
            const bool passes = s.alpha[1] > 0.0f ? float(run.amin) / 255.0f - s.alpha[0] > 0.001f
                                                  : float(run.amax) / 255.0f - s.alpha[0] < -0.001f;
            if (!passes) {
                return s;
            }
        }
        made = s;
        made.blend = blend_of(SCE_GXM_BLEND_FUNC_NONE, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, s.blend & 0xF);
        made.variant &= ~uint32_t(F_AT);
        counts_.solid_runs++;
        return made;
    }

    // A native draw's run's set-up: one kept (kept_) that was made from what the registers hold now, or made
    // (make_setup) and kept. A run's registers are the same frame after frame, and the runs of one material have the
    // same: a map's view has a few hundred set-ups, which stay in the CPU's cache (docs/port/VITA.md, "Set-ups
    // kept"). Kept: a set-up that draws, with no texture or one from the uploads. A run remembers where its own was
    // (Run::kept), and looks by the registers only when that one is no longer it. What is looked at again each
    // time, being cheap or the renderer's own state: the buffer drawn into and its size, that the texture's memory
    // is not a buffer the game drew into, and the texture by what the uploads since have left there (bind).
    const Setup &setup_of(uint16_t &place_kept, uint32_t prim, Setup &made) {
        const GsRegisterFile &r = front_.registers();
        const uint32_t c = bits(prim, 9, 1);
        const uint64_t regs[12] = {r.reg[gs_reg::frame_1 + c],    r.reg[gs_reg::zbuf_1 + c],  r.reg[gs_reg::test_1 + c],
                                   r.reg[gs_reg::scissor_1 + c],  r.reg[gs_reg::xyoffset_1 + c], r.reg[gs_reg::fba_1 + c],
                                   r.reg[gs_reg::alpha_1 + c],    r.reg[gs_reg::tex0_1 + c],  r.reg[gs_reg::tex1_1 + c],
                                   r.reg[gs_reg::clamp_1 + c],    r.reg[gs_reg::fogcol],      r.reg[gs_reg::texa]};
        // (FRAME's FBP apart: the game draws each frame into the other of its two, and a set-up has nothing of the
        // frame's place but which of the screens it is, found again below)
        auto from_these = [&](const Kept &k) {
            return k.valid && k.prim == prim && k.lines == lines_ && k.bound_serial == bound_serial_ &&
                   (!k.indexed || k.clut_id == clut_id_) && ((regs[0] ^ k.regs[0]) & ~uint64_t(0x1FF)) == 0 &&
                   memcmp(regs + 1, k.regs + 1, sizeof(regs) - sizeof(regs[0])) == 0;
        };
        Kept *k = &kept_[place_kept & (KEPT - 1)];
        uint32_t place = 0;
        if (!from_these(*k)) {
            const bool indexed = indexed_psm(bits(regs[7], 20, 6));
            uint32_t h = (prim ^ uint32_t(regs[0] >> 9) ^ uint32_t(regs[0] >> 32)) * 0x9E3779B1u;
            for (int i = 1; i < 12; i++) {
                h = (h ^ uint32_t(regs[i])) * 0x85EBCA6Bu;
                h = (h ^ uint32_t(regs[i] >> 32)) * 0xC2B2AE35u;
            }
            if (indexed) {
                h = (h ^ uint32_t(clut_id_) ^ uint32_t(clut_id_ >> 32)) * 0x85EBCA6Bu;
            }
            place = (h ^ (h >> 15)) & (KEPT - 1);
            k = from_these(kept_[place]) ? &kept_[place] : from_these(kept_[place ^ 1]) ? &kept_[place ^ 1] : nullptr;
            if (k) {
                place_kept = uint16_t(k - kept_.data());
            }
        }
        if (k) {
            const int screen = surface_of(r, c);
            if (screen >= 0 &&
                (screen == k->s.screen ? regs[0] == k->regs[0] || screen < SCREENS : screen < SCREENS && k->s.screen < SCREENS) &&
                screens_[screen].gw == k->s.gw && (screen < SCREENS || screens_[screen].gh == k->s.gh)) {
                bool same = true;
                if (const Bound *texture = k->s.texture) {
                    uint32_t down = 0;
                    same = source_surface(bits(regs[7], 0, 14), bits(regs[7], 14, 6), down) < 0 &&
                           (texture->epoch == owners_.epoch() ? texture->ok : bind(r, c, 0, 0) == texture);
                }
                if (same) {
                    if (k->s.texture) {
                        k->s.texture->used = uint32_t(counts_.scenes);
                    }
                    if (snapshot_valid_ && snapshot_of_ == screen) {
                        snapshot_valid_ = false; // (as make_setup: the frame is no longer what its copy holds)
                    }
                    counts_.setups_kept++;
                    k->s.screen = screen;
                    k->regs[0] = regs[0];
                    k->used = uint32_t(counts_.scenes);
                    return k->s;
                }
            }
        }
        make_setup(r, prim, true, 0, 0, made);
        counts_.setups_made++;
        if (!made.draw || (made.variant & F_SURF)) {
            if (k) {
                k->valid = false; // (the registers' set-up is no longer one that is kept)
            }
            return made;
        }
        if (!k) {
            // (in one of the two places the registers name: the one not kept, or the one not asked for the longest)
            Kept &a = kept_[place], &b = kept_[place ^ 1];
            k = !a.valid ? &a : !b.valid ? &b : uint32_t(counts_.scenes) - a.used >= uint32_t(counts_.scenes) - b.used ? &a : &b;
        }
        place_kept = uint16_t(k - kept_.data());
        k->valid = true;
        k->used = uint32_t(counts_.scenes);
        k->prim = prim;
        k->lines = lines_;
        k->bound_serial = bound_serial_;
        k->indexed = made.texture && indexed_psm(bits(regs[7], 20, 6));
        k->clut_id = clut_id_;
        memcpy(k->regs, regs, sizeof(regs));
        k->s = made;
        return made;
    }

    void set(void *buffer, const Uniform &uniform, uint32_t count, const float *data) {
        if (buffer && uniform) { // (a uniform the compiler found unused has no parameter)
            uniform.set(buffer, count, data);
            tape_uniform(uniform, count, data);
        }
    }

    void stream(const void *vertices) {
        if (last_stream_ != vertices) {
            sceGxmSetVertexStream(context_, 0, vertices);
            tape_2(T_STREAM, vertices);
            last_stream_ = vertices;
        }
    }

    // The scene, the programs and the pixel state of a draw set, each only when it changed. False: not drawn
    bool apply(const Setup &s, const VertexProgram &vertex, uint32_t which) {
        FragmentProgram *f = fragment_program(s.variant, s.blend, which, ms_for(s.screen));
        if (!f) {
            counts_.shader_misses++;
            return false;
        }
        if (open_ != s.screen) {
            if (open_ >= 0) {
                end_scene(s.screen);
            }
            begin_scene(s.screen);
        }
        if (s.stencil && !date_run_) {
            clear_stencil(); // (the first of a run of draws that test the frame's alpha: the game cleared it)
        }
        if (last_vertex_ != vertex.program) {
            sceGxmSetVertexProgram(context_, vertex.program);
            tape_2(T_VERTEX, vertex.program);
            last_vertex_ = vertex.program;
            vertex_uniforms_ = false;
        }
        bool uniforms = !fragment_uniforms_ || memcmp(s.alpha, last_alpha_, sizeof(s.alpha)) != 0 ||
                        memcmp(s.fogcol, last_fogcol_, sizeof(s.fogcol)) != 0 || memcmp(fog_ab_, last_fog_ab_, sizeof(fog_ab_)) != 0;
        if (last_fragment_ != f->program) {
            sceGxmSetFragmentProgram(context_, f->program);
            tape_2(T_FRAGMENT, f->program);
            last_fragment_ = f->program;
            uniforms = true;
        }
        if (uniforms && f->shader->uniforms) {
            void *buffer = nullptr;
            checked(sceGxmReserveFragmentDefaultUniformBuffer(context_, &buffer), "sceGxmReserveFragmentDefaultUniformBuffer");
            tape_1(T_RESERVE_F);
            set(buffer, f->shader->fogcol, 4, s.fogcol);
            set(buffer, f->shader->alpha, 4, s.alpha);
            set(buffer, f->shader->fogab, 4, fog_ab_);
            memcpy(last_alpha_, s.alpha, sizeof(s.alpha));
            memcpy(last_fogcol_, s.fogcol, sizeof(s.fogcol));
            memcpy(last_fog_ab_, fog_ab_, sizeof(fog_ab_));
            fragment_uniforms_ = true;
        }
        if (s.texture && (!texture_set_ || memcmp(&last_texture_, &s.texture->texture, sizeof(SceGxmTexture)) != 0)) {
            checked(sceGxmSetFragmentTexture(context_, 0, &s.texture->texture), "sceGxmSetFragmentTexture");
            tape_texture(s.texture->texture);
            last_texture_ = s.texture->texture;
            texture_set_ = true;
        }
        if (last_stencil_ != s.stencil) {
            if (s.stencil == 0) {
                stencil_func(SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP);
            } else if (s.stencil == 4) {
                sceGxmSetFrontStencilRef(context_, 1);
                tape_2(T_STENCIL_REF, reinterpret_cast<const void *>(uintptr_t(1)));
                stencil_func(SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP,
                             SCE_GXM_STENCIL_OP_REPLACE);
            } else {
                sceGxmSetFrontStencilRef(context_, s.stencil == 3 ? 1 : 0);
                tape_2(T_STENCIL_REF, reinterpret_cast<const void *>(uintptr_t(s.stencil == 3 ? 1 : 0)));
                stencil_func(SCE_GXM_STENCIL_FUNC_EQUAL, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP,
                             s.stencil == 1 ? SCE_GXM_STENCIL_OP_INCR : SCE_GXM_STENCIL_OP_KEEP);
            }
            last_stencil_ = s.stencil;
        }
        date_run_ = s.stencil != 0;
        uint32_t z = uint32_t(s.zfunc) | uint32_t(s.zwrite);
        if (last_z_ != z) {
            depth(s.zfunc, s.zwrite);
            last_z_ = z;
        }
        return true;
    }

    void stencil_func(SceGxmStencilFunc func, SceGxmStencilOp fail, SceGxmStencilOp zfail, SceGxmStencilOp zpass) {
        sceGxmSetFrontStencilFunc(context_, func, fail, zfail, zpass, 0xFF, 0xFF);
        if (tape_open_ && !tape_pause_) {
            tape_.push_back(T_STENCIL_FUNC | (uint32_t(func) >> 25) << 8 | uint32_t(fail) << 12 | uint32_t(zfail) << 16 | uint32_t(zpass) << 20);
        }
    }

    void depth(SceGxmDepthFunc func, bool write) {
        sceGxmSetFrontDepthFunc(context_, func);
        sceGxmSetFrontDepthWriteEnable(context_, write ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED);
        if (tape_open_ && !tape_pause_) {
            tape_.push_back(T_DEPTH | (uint32_t(func) >> 22) << 8 | uint32_t(write) << 31);
        }
    }

    // The chip's draw call: counted, and kept for a picture between
    int draw_call(const void *indices, uint32_t count, bool counted = true) {
        draw_calls += counted;
        if (tape_open_ && !tape_pause_) {
            tape_.push_back(T_DRAW);
            tape_.push_back(uint32_t(uintptr_t(indices)));
            tape_.push_back(count);
        }
        return sceGxmDraw(context_, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices, count);
    }

    // ---- The tape (a picture between; the comment at T_VERTEX) ------------------------------------------------
    void tape_1(uint32_t op) {
        if (tape_open_ && !tape_pause_) {
            tape_.push_back(op);
        }
    }
    void tape_2(uint32_t op, const void *address) {
        if (tape_open_ && !tape_pause_) {
            tape_.push_back(op);
            tape_.push_back(uint32_t(uintptr_t(address)));
        }
    }
    void tape_uniform(const Uniform &uniform, uint32_t count, const float *data) {
        if (tape_open_ && !tape_pause_) {
            const size_t at = tape_.size();
            tape_.resize(at + 2 + count);
            tape_[at] = T_UNIFORM | count << 8;
            tape_[at + 1] = uint32_t(uintptr_t(&uniform));
            memcpy(&tape_[at + 2], data, size_t(count) * 4);
        }
    }
    void tape_texture(const SceGxmTexture &texture) {
        if (tape_open_ && !tape_pause_) {
            const size_t at = tape_.size();
            tape_.resize(at + 1 + TEXTURE_WORDS);
            tape_[at] = T_TEXTURE;
            memcpy(&tape_[at + 1], &texture, sizeof(texture));
        }
    }
    // The uniforms just set hold vertex matrices made with a camera that moves: what a picture needs to make its own
    // (held: the matrices are the picture's already, the arm's: arm_between)
    void tape_move(const VertexProgram &program, uint32_t camera, const Setup &s, const float *vm0, const float *vm1, bool far,
                   bool cut, bool held = false) {
        if (!tape_open_ || tape_pause_) {
            return;
        }
        const size_t at = tape_.size(), matrices = vm1 ? 2 : 1;
        tape_.resize(at + 8 + 16 * matrices);
        tape_[at] = T_MOVE | (vm1 ? T_MOVE_SKIN : 0) | (far ? T_MOVE_FAR : 0) | (cut ? T_MOVE_CUT : 0) | (held ? T_MOVE_HELD : 0);
        tape_[at + 1] = uint32_t(uintptr_t(&program));
        tape_[at + 2] = camera;
        const float placed[5] = {s.gw, s.gh, s.ofx, s.ofy, s.zmax};
        memcpy(&tape_[at + 3], placed, sizeof(placed));
        memcpy(&tape_[at + 8], vm0, 64);
        if (vm1) {
            memcpy(&tape_[at + 24], vm1, 64);
        }
        if (tape_serial_ == 0xFFFFFFFFu) {
            tape_serial_ = cams_serial_;
        } else if (tape_serial_ != cams_serial_) {
            tape_bad_ = true; // (two of the game's frames in one tape)
        }
        tape_moves_ += !held; // (the arm's moves alone make no picture between: nothing else would move in it)
    }

    // The arm and what it holds (RD_KIND_ARM: placed in the world just before the eye, drawn by the world's camera)
    // with pictures between: its places before the eye in the frame, and the frame before's. A picture between moves
    // the world's models by the camera half way back to the frame before's, and the arm with it, so that it kept its
    // place on the screen for the picture and the frame after it: it moved only every other picture over a world
    // moving with each, a judder while walking with a weapon swung or a bow drawn. It is drawn half way between its
    // two places before the eye instead.
    struct ArmPlace {
        uint32_t key[5]; // RdDraw's kind and id, and which of the draws of those it is in the frame
        float model[2][16]; // the part (and its parent's) to the eye: the camera's world to view by the model's
        float screen[16];   // the camera's view to screen (its world to screen is this by its world to view)
    };
    std::vector<ArmPlace> arm_now_, arm_before_;

    // A draw of the arm met (sets: 1, or 2 for program 0x280's parent): kept for the next frame; true, `out` the picture
    // between's vertex matrices: half way between its place before the eye in the frame before and in this one, or where
    // it is in this one when it was not drawn in the frame before or has not moved (held still before the eye, it is not
    // to be moved with the world: a bow drawn while walking jumped every other picture)
    bool arm_between(const RdDraw &d, const RdCamera &cam, int sets, float out[2][16]) {
        ArmPlace p;
        p.key[0] = d.kind;
        p.key[1] = d.id[0];
        p.key[2] = d.id[1];
        p.key[3] = d.id[2];
        p.key[4] = 0;
        for (const ArmPlace &a : arm_now_) {
            p.key[4] += memcmp(a.key, p.key, 4 * sizeof(uint32_t)) == 0;
        }
        moved(&cam.view[0][0], &d.model[0][0], p.model[0]);
        moved(&cam.view[0][0], &d.parent[0][0], p.model[1]);
        memcpy(p.screen, &cam.screen[0][0], sizeof(p.screen));
        if (arm_now_.size() < 256) {
            arm_now_.push_back(p);
        }
        if (!prev_cams_ok_ || cams_cut_) {
            return false;
        }
        for (const ArmPlace &a : arm_before_) {
            if (memcmp(a.key, p.key, sizeof(p.key)) != 0) {
                continue;
            }
            // (the view half way too: a bow drawn zooms in. Not past a third: another view, as the menus')
            bool near = true, same = true;
            float screen[16];
            for (int i = 0; i < 16 && near; i++) {
                const float gap = fabsf(a.screen[i] - p.screen[i]);
                near = gap <= 0.34f * (std::max(fabsf(a.screen[i]), fabsf(p.screen[i])) + 1e-3f) || gap < 1e-4f;
                same = same && gap <= 1e-3f * (fabsf(p.screen[i]) + 1.0f);
                screen[i] = 0.5f * (a.screen[i] + p.screen[i]);
            }
            if (!near || (same && memcmp(a.model, p.model, 64 * sets) == 0)) {
                break; // (another view: or it has not moved before the eye)
            }
            for (int k = 0; k < sets; k++) {
                float m[16];
                if (!model_between(a.model[k], p.model[k], 0.5, m)) {
                    memcpy(m, p.model[k], sizeof(m)); // (a jump: or a parent's slot of no matrix, never read)
                }
                moved(same ? p.screen : screen, m, out[k]);
            }
            counts_.between_arm++;
            return true;
        }
        for (int k = 0; k < sets; k++) {
            moved(&cam.world_screen[0][0], k ? &d.parent[0][0] : &d.model[0][0], out[k]); // (where it is now)
        }
        return true;
    }
    // Draws that are the frame's alone: not kept. The scene's state is no longer what the tape last had, so after
    // them every part of it is set again.
    void tape_pause(uint32_t why) { tape_pause_ |= why; }
    void tape_resume(uint32_t why) {
        if (!(tape_pause_ & why)) {
            return;
        }
        tape_pause_ &= ~why;
        if (between_on_) {
            last_vertex_ = nullptr;
            last_fragment_ = nullptr;
            texture_set_ = false;
            last_z_ = 0xFFFFFFFFu;
            last_stencil_ = 0xFF;
            last_stream_ = nullptr;
            fragment_uniforms_ = false;
            vertex_uniforms_ = false;
        }
    }
    void tape_forget() {
        tape_.clear();
        tape_arenas_.clear();
        tape_done_ = true;
        tape_slot_ = -1;
        between_ready_ = -1;
    }

    // The frame's camera of index `index` (a native draw's), met for the first time in the frame: paired with the
    // frame before's of that index
    TapeCamera &tape_camera(uint64_t value, uint32_t index, const RdCamera &cam) {
        const uint32_t serial = uint32_t(value >> 32) & 0xFFFFFF;
        if (serial != cams_serial_) { // (the game's next frame)
            prev_cams_.swap(tape_cams_);
            tape_cams_.clear();
            arm_before_.swap(arm_now_);
            arm_now_.clear();
            prev_cams_ok_ = serial == ((cams_serial_ + 1) & 0xFFFFFF);
            cams_serial_ = serial;
            cams_cut_ = false;
            cams_moving_ = 0;
        }
        if (index >= tape_cams_.size()) {
            tape_cams_.resize(index + 1);
        }
        TapeCamera &c = tape_cams_[index];
        if (c.known) {
            return c;
        }
        c.known = true;
        c.cam = cam;
        if (cam.mode == 2 || !prev_cams_ok_) {
            return c; // (before the eye: where it is whatever the camera does; or no frame before)
        }
        // (the frame before's of its own kind, in their order: the mirrored world is drawn every other frame
        // (NativeDraw_KeepReflection), and by its index alone the world's camera was paired with the mirror's)
        int nth = 0;
        for (uint32_t i = 0; i < index; i++) {
            nth += tape_cams_[i].known && tape_cams_[i].cam.mode == cam.mode && tape_cams_[i].cam.projection == cam.projection;
        }
        for (size_t i = 0; i < prev_cams_.size() && c.from < 0; i++) {
            if (prev_cams_[i].known && prev_cams_[i].cam.mode == cam.mode && prev_cams_[i].cam.projection == cam.projection &&
                nth-- == 0) {
                c.from = int(i);
            }
        }
        if (c.from < 0) {
            return c;
        }
        const RdCamera &prev = prev_cams_[c.from].cam;
        if (memcmp(prev.view, cam.view, sizeof(cam.view)) == 0) {
            return c;
        }
        bool proper_a = false, proper_b = false;
        const InterpCamera a = interp_of(prev, proper_a), b = interp_of(cam, proper_b);
        if (!proper_a || !proper_b) {
            return c;
        }
        const MouseTurn none = {0.0, 0.0};
        if (interp_cameras_cut(&a, none, &b, none)) {
            cams_cut_ = true; // (the camera jumped: no picture between, as on the PS2)
            return c;
        }
        c.moves = screen_move(cam, a, c.before);
        cams_moving_ += c.moves;
        return c;
    }

    // The frame's cameras at a picture's time, t of the way from the frame before's
    void cameras_at(double t) {
        for (size_t i = 0; i < tape_cams_.size(); i++) {
            TapeCamera &c = tape_cams_[i];
            c.cut = false;
            if (!c.known || !c.moves) {
                continue;
            }
            bool proper = false;
            const InterpCamera a = interp_of(prev_cams_[c.from].cam, proper), b = interp_of(c.cam, proper);
            const InterpCamera m = interp_camera_between(&a, &b, t);
            if (!screen_move(c.cam, m, c.at)) {
                memcpy(c.at, c.before, sizeof(c.at));
            }
            if (c.cam.mode == 1 && cut_ok_ && port_reflection_clip()) {
                // (the mirror's cut at the water, in the picture's screen space: vu1_mirror_plane of that camera)
                RdCamera at = c.cam;
                moved(c.at, &c.cam.world_screen[0][0], &at.world_screen[0][0]);
                for (int row = 0; row < 3; row++) {
                    for (int col = 0; col < 3; col++) {
                        at.view[col][row] = float(m.r[row][col]);
                    }
                    at.view[3][row] = float(m.t[row]);
                }
                c.cut = vu1_mirror_plane(at, c.plane);
            }
        }
    }

    // A vertex matrix on to the chip's clip space (draw_native's and clip_rows' maths)
    static void rows_of(const float *vm, const float *placed, bool far, float rows[4][4]) {
        const float gw = placed[0], gh = placed[1], ofx = placed[2], ofy = placed[3], zmax = placed[4];
        const float ax = -(ofx - 0.5f) * (2.0f / gw) - 1.0f, ay = -(ofy - 0.5f) * (2.0f / gh) - 1.0f;
        for (int col = 0; col < 4; col++) {
            float x = vm[col * 4], y = vm[col * 4 + 1], z = vm[col * 4 + 2], w = vm[col * 4 + 3];
            rows[0][col] = x * (2.0f / gw) + w * ax;
            rows[1][col] = -(y * (2.0f / gh) + w * ay);
            rows[2][col] = far ? -w : z * (2.0f / zmax) - w;
            rows[3][col] = w;
        }
    }

    // The tape given to the chip again, in the scene that is open
    // A picture between's world is whole (T_SPLIT): the rest drawn into its own buffer at the whole size, over the
    // world scaled up
    void between_split() {
        Screen &sc = *between_into_;
        between_into_ = nullptr;
        SceGxmNotification world = {&notify_[FLOW_NOTIFY + BETWEEN_NOTIFY + 1], between_serial_ + 1};
        checked(sceGxmEndScene(context_, nullptr, flow.events ? &world : nullptr), "sceGxmEndScene (a picture between's world)");
        SceGxmColorSurface *surface = &sc.surface;
        if (rest_target_) {
            flat_surface(rest_surface_, sc);
            surface = &rest_surface_;
        }
        checked(sceGxmBeginScene(context_, 0, rest_target_ ? rest_target_ : targets_[sc.size], nullptr, nullptr, nullptr, surface,
                                 &between_depth_),
                "sceGxmBeginScene (a picture between's rest)");
        sceGxmSetFrontVisibilityTestEnable(context_, SCE_GXM_VISIBILITY_TEST_DISABLED);
        sceGxmSetCullMode(context_, SCE_GXM_CULL_NONE);
        composite(world_[1], sc, rest_target_ == nullptr && msaa_ != SCE_GXM_MULTISAMPLE_NONE, tape_mirror_);
        sceGxmSetViewport(context_, sc.vx + sc.vw / 2.0f, sc.vw / 2.0f, float(sc.h) / 2.0f, -(float(sc.h) / 2.0f), 0.5f, 0.5f);
    }

    void tape_play(uint32_t draws = 0xFFFFFFFFu) { // (draws: only the first so many, for tape_profile)
        const uint32_t *w = tape_.data(), *const end = w + tape_.size();
        void *buffer = nullptr;
        uint32_t drawn = 0;
        while (w < end) {
            switch (*w & 0xFF) {
            case T_VERTEX:
                sceGxmSetVertexProgram(context_, reinterpret_cast<SceGxmVertexProgram *>(uintptr_t(w[1])));
                w += 2;
                break;
            case T_FRAGMENT:
                sceGxmSetFragmentProgram(context_, reinterpret_cast<SceGxmFragmentProgram *>(uintptr_t(w[1])));
                w += 2;
                break;
            case T_STREAM:
                sceGxmSetVertexStream(context_, 0, reinterpret_cast<const void *>(uintptr_t(w[1])));
                w += 2;
                break;
            case T_STENCIL_REF:
                sceGxmSetFrontStencilRef(context_, w[1]);
                w += 2;
                break;
            case T_RESERVE_V:
                buffer = nullptr;
                sceGxmReserveVertexDefaultUniformBuffer(context_, &buffer);
                w += 1;
                break;
            case T_RESERVE_F:
                buffer = nullptr;
                sceGxmReserveFragmentDefaultUniformBuffer(context_, &buffer);
                w += 1;
                break;
            case T_UNIFORM: {
                const uint32_t count = *w >> 8;
                if (buffer) {
                    reinterpret_cast<const Uniform *>(uintptr_t(w[1]))->set(buffer, count, reinterpret_cast<const float *>(w + 2));
                }
                w += 2 + count;
                break;
            }
            case T_TEXTURE:
                sceGxmSetFragmentTexture(context_, 0, reinterpret_cast<const SceGxmTexture *>(w + 1));
                w += 1 + TEXTURE_WORDS;
                break;
            case T_STENCIL_FUNC:
                sceGxmSetFrontStencilFunc(context_, SceGxmStencilFunc((*w >> 8 & 0xF) << 25), SceGxmStencilOp(*w >> 12 & 0xF),
                                          SceGxmStencilOp(*w >> 16 & 0xF), SceGxmStencilOp(*w >> 20 & 0xF), 0xFF, 0xFF);
                w += 1;
                break;
            case T_DEPTH:
                sceGxmSetFrontDepthFunc(context_, SceGxmDepthFunc((*w >> 8 & 0xF) << 22));
                sceGxmSetFrontDepthWriteEnable(context_, *w >> 31 ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED);
                w += 1;
                break;
            case T_SPLIT:
                if (between_into_) {
                    between_split();
                }
                w += 1;
                break;
            case T_DRAW:
                if (drawn++ < draws) {
                    sceGxmDraw(context_, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
                               reinterpret_cast<const void *>(uintptr_t(w[1])), w[2]);
                    draw_calls++;
                }
                w += 3;
                break;
            case T_MOVE: {
                const bool skin = (*w & T_MOVE_SKIN) != 0;
                const VertexProgram &program = *reinterpret_cast<const VertexProgram *>(uintptr_t(w[1]));
                const TapeCamera &c = tape_cams_[w[2]];
                const float *placed = reinterpret_cast<const float *>(w + 3);
                float vm[2][16], rows[8][4], cut[2][4];
                for (int k = 0; k < (skin ? 2 : 1); k++) {
                    if (*w & T_MOVE_HELD) {
                        memcpy(vm[k], w + 8 + 16 * k, 64);
                    } else {
                        moved(c.at, reinterpret_cast<const float *>(w + 8 + 16 * k), vm[k]);
                    }
                    rows_of(vm[k], placed, (*w & T_MOVE_FAR) != 0, &rows[k * 4]);
                    for (int col = 0; col < 4; col++) {
                        const float *v = &vm[k][col * 4];
                        cut[k][col] = c.plane[0] * v[0] + c.plane[1] * v[1] + c.plane[2] * v[2] + c.plane[3] * v[3];
                    }
                }
                if (buffer && skin) {
                    program.sets.set(buffer, 32, &rows[0][0]);
                    if ((*w & T_MOVE_CUT) && c.cut && program.cut) {
                        program.cut.set(buffer, 8, &cut[0][0]);
                    }
                } else if (buffer) {
                    for (int i = 0; i < 4; i++) {
                        if (program.m[i]) {
                            program.m[i].set(buffer, 4, rows[i]);
                        }
                    }
                    if ((*w & T_MOVE_CUT) && c.cut && program.cut) {
                        program.cut.set(buffer, 4, cut[0]);
                    }
                }
                w += 8 + (skin ? 32 : 16);
                break;
            }
            default:
                fprintf(stderr, "[vita gs] a picture between's tape has a word it does not know (0x%08x)\n", unsigned(*w));
                return;
            }
        }
    }

    // KF4_VITA_BETWEEN_PROFILE=N, a measurement: at the Nth picture between, where the chip's time for a picture goes.
    // The frame's kept draws are drawn again and again into the picture's buffer, each time more of them, and the
    // chip's time from the scene's end to its last pixel is printed with what the added draws were; then all of them
    // with the pixels kept to one corner tile, which leaves the vertices' share.
    void tape_profile(Screen &sc) {
        struct Draw {
            uint32_t indices;
            uint64_t key;
        };
        std::vector<Draw> draws;
        uint64_t key = 0;
        uint32_t depth = 0; // (the depth test's function, and whether it writes: in the key's top byte)
        for (const uint32_t *w = tape_.data(), *const end = w + tape_.size(); w < end;) {
            switch (*w & 0xFF) {
            case T_VERTEX: case T_STREAM: case T_STENCIL_REF: w += 2; break;
            case T_FRAGMENT:
                key = ~0ull;
                for (const auto &f : fragment_programs_) {
                    if (uintptr_t(f.second.program) == w[1]) {
                        key = f.first;
                    }
                }
                w += 2;
                break;
            case T_RESERVE_V: case T_RESERVE_F: case T_STENCIL_FUNC: w += 1; break;
            case T_DEPTH: depth = (*w >> 8 & 0xF) | (*w >> 31) << 4; w += 1; break;
            case T_UNIFORM: w += 2 + (*w >> 8); break;
            case T_TEXTURE: w += 1 + TEXTURE_WORDS; break;
            case T_SPLIT: w += 1; break;
            case T_DRAW: draws.push_back({w[2], key | uint64_t(depth) << 56}); w += 3; break;
            case T_MOVE: w += 8 + ((*w & T_MOVE_SKIN) ? 32 : 16); break;
            default: return;
            }
        }
        auto timed = [&](uint32_t count, bool corner) {
            sceGxmFinish(context_);
            checked(sceGxmBeginScene(context_, 0, targets_[sc.size], nullptr, nullptr, nullptr, &sc.surface, &between_depth_), "sceGxmBeginScene (profile)");
        sceGxmSetFrontVisibilityTestEnable(context_, SCE_GXM_VISIBILITY_TEST_DISABLED);
            sceGxmSetViewport(context_, sc.vx + sc.vw / 2.0f, sc.vw / 2.0f, float(sc.h) / 2.0f, -(float(sc.h) / 2.0f), 0.5f, 0.5f);
            sceGxmSetCullMode(context_, SCE_GXM_CULL_NONE);
            if (corner) {
                sceGxmSetRegionClip(context_, SCE_GXM_REGION_CLIP_OUTSIDE, 0, 0, 31, 31);
            }
            tape_play(count);
            if (corner) {
                sceGxmSetRegionClip(context_, SCE_GXM_REGION_CLIP_OUTSIDE, 0, 0, SCREEN_W - 1, SCREEN_H - 1);
            }
            between_serial_++;
            SceGxmNotification n = {&notify_[BETWEEN_NOTIFY], between_serial_};
            const uint64_t from = now_us();
            checked(sceGxmEndScene(context_, nullptr, &n), "sceGxmEndScene (profile)");
            while (notify_[BETWEEN_NOTIFY] != between_serial_ && now_us() - from < 500000) {
                sceKernelDelayThread(50);
            }
            return double(now_us() - from) / 1000.0;
        };
        const uint32_t total = uint32_t(draws.size()), steps = 24;
        fprintf(stderr, "[vita gs] the chip's time for a picture of %u draws (vblank %llu):\n", total, (unsigned long long)vblanks_);
        fprintf(stderr, "[vita gs]   no draws: %.2f ms; all, pixels in one corner tile only: %.2f ms; all: %.2f ms\n", timed(0, false),
                timed(total, true), timed(total, false));
        uint32_t before = 0;
        const uint32_t singly = std::min<uint32_t>(total, 12); // (the first draws one at a time: the frame's clears)
        for (uint32_t step = 1; step <= singly + steps; step++) {
            const uint32_t count = step <= singly ? step : std::max(singly, total * (step - singly) / steps);
            if (count == before) {
                continue;
            }
            const double ms = timed(count, false);
            std::map<uint64_t, std::pair<uint32_t, uint32_t>> kinds;
            for (uint32_t i = before; i < count; i++) {
                kinds[draws[i].key].first++;
                kinds[draws[i].key].second += draws[i].indices / 3;
            }
            fprintf(stderr, "[vita gs]   the first %u draws: %.2f ms; added:", count, ms);
            for (const auto &k : kinds) {
                // (the pixel program's variant, its blend as blend_of made it, 1 for a mesh's; draws, triangles)
                fprintf(stderr, " [v%x b%x %u z%x: %u draws %u tris]", unsigned(k.first & 0xFFFF), unsigned(k.first >> 16 & 0xFFFFFFFF),
                        unsigned(k.first >> 48 & 0xFF), unsigned(k.first >> 56), k.second.first, k.second.second);
            }
            fprintf(stderr, "\n");
            before = count;
        }
    }

    // A buffer queued for the screen, after the one that is there
    void show(Screen &s) {
        if (!between_on_) {
            DisplayData d = {s.pixels, nullptr, 0, -1, uint32_t(vblanks_), s.size, s.world, 2, s.phys, now_us()};
            sceGxmPadHeartbeat(&s.surface, s.sync);
            checked(sceGxmDisplayQueueAddEntry(screens_[shown_].sync, s.sync, &d), "sceGxmDisplayQueueAddEntry");
            return;
        }
        if (s.phys == on_display_phys_) {
            return;
        }
        // (the comment at on_screen: the queue's own sync objects are two that no scene has)
        DisplayData d = {s.pixels, s.done_any ? &notify_[s.done_slot] : nullptr, s.done_serial, on_display_phys_, uint32_t(vblanks_),
                         s.size, s.world, port_frame_interp() && between_active() ? 1 : 2, s.phys, now_us()};
        SceGxmSyncObject *from = flip_sync_[flips_ & 1], *to = flip_sync_[~flips_ & 1];
        flips_++;
        on_screen[s.phys].fetch_add(1);
        display_queued.fetch_add(1);
        sceGxmPadHeartbeat(&s.surface, to);
        const uint64_t add_from = now_us();
        checked(sceGxmDisplayQueueAddEntry(from, to, &d), "sceGxmDisplayQueueAddEntry");
        flow.note("queued, others queued", s.phys, display_queued.load() - 1);
        screen_waited(now_us() - add_from); // (the queue full: the screen is behind)
        on_display_phys_ = s.phys;
    }

    // Each 60 vblanks, how long they took: when that is over 2.5% more than the PS2's twice in a row (the game is
    // running slow), no picture between is drawn for the next 120 vblanks, so that they are never what holds the
    // game under its speed for long; then they are tried again, and a try that is slow again at once rests twice as
    // long, up to 8 seconds. Once is not enough, and a vblank of over 100 ms counts as one of the PS2's: a map's
    // load or a mesh first seen is not the game running slow. (Not in a run that is not paced: --fast.)
    // By the threads' own times (pace_by_room) that rest is only for what those do not show, the chip's lateness, and
    // only if the last frames were slow too; it and the others then last until there is room (pace_frame).
    void between_pace(bool shown) {
        const uint64_t now = now_us();
        const bool by_room = pace_by_room() && !port_options.fast;
        if (by_room) {
            pace_frame(now, shown);
        }
        if (pace_last_) {
            pace_sum_ += now - pace_last_ > 100000 ? 16683 : now - pace_last_;
        }
        pace_last_ = now;
        if (++pace_count_ < 60) {
            return;
        }
        if (!port_options.fast) {
            const bool slow_now = pace_sum_ > uint64_t(60.0 * 16683.4 * 1.025);
            const bool slow = slow_now && pace_was_slow_ && (!by_room || pace_slow());
            const bool active = between_active();
            pace_was_slow_ = slow_now;
            static const int log = getenv("KF4_VITA_BETWEEN_LOG") ? atoi(getenv("KF4_VITA_BETWEEN_LOG")) : 0;
            if (log && (slow_now || active != pace_was_active_)) {
                fprintf(stderr, "[vita gs] vblank %llu: 60 vblanks in %.1f ms, pictures between %s\n", (unsigned long long)vblanks_,
                        double(pace_sum_) / 1000.0, active ? "on" : "resting");
            }
            pace_was_active_ = active;
            if (slow && by_room) {
                if (active) {
                    between_rest(120);
                }
            } else if (slow && active) {
                slow_until_ = vblanks_ + slow_rest_;
                slow_rest_ = std::min<uint64_t>(slow_rest_ * 2, between_old() ? 1800 : 480);
                slow_tried_ = 0;
                counts_.between_slow_windows++;
            } else if (slow) {
                slow_until_ = std::max(slow_until_, vblanks_ + 120); // (without them: no use trying yet)
            } else if (active && ++slow_tried_ >= 3) {
                slow_rest_ = between_old() ? 300 : by_room ? 30 : 120; // (three seconds at speed with them)
            }
        }
        pace_sum_ = 0;
        pace_count_ = 0;
    }

    // A game frame's times, taken as it is shown: the DMA thread's work with a picture between (its waits left out; what the
    // picture took, or would, by its share of the last ones' frames, and a third of that for the draws kept) and the
    // game's thread's. A rest ends when the last twelve frames had room for the pictures: 30 vblanks at least, twice as
    // many after each that comes again within three seconds, up to 8 seconds: a place at the edge of it stays at 30.
    void pace_frame(uint64_t now, bool shown) {
        if (port_frame_interp()) {
            port_hud = 1; // (the threads' times are counted while it is set)
        }
        pace_vblanks_since_++;
        if (shown) {
            const uint32_t dma_at = port_hud_dma_work_us, idle_at = port_hud_game_idle_us;
            const uint32_t us = uint32_t(now - pace_from_), idle = idle_at - pace_idle_;
            const uint32_t all = dma_at - pace_dma_, waited = pace_waited_ - pace_waited_from_;
            const uint32_t dma = all > waited ? all - waited : 0;
            // (not a load's, nor the first after the counting began)
            if (pace_vblanks_since_ <= 4 && dma < 500000 && idle < us + 100000) {
                const float work = dma > between_us_ ? float(dma - between_us_) : 0.0f;
                if (between_us_ && work > 0.0f) {
                    between_share_ += (std::min(float(between_us_) / work, 0.5f) - between_share_) / 16.0f;
                }
                pace_frames_[pace_frame_++ % PACE_FRAMES] = {uint32_t(work * (1.0f + between_share_ * (tape_live_ ? 1.0f : 1.35f))),
                                                            us > idle ? us - idle : 0, us, pace_vblanks_since_};
            }
            pace_from_ = now;
            pace_dma_ = dma_at;
            pace_idle_ = idle_at;
            pace_waited_from_ = pace_waited_;
            pace_vblanks_since_ = 0;
            between_us_ = 0;
        }
        if (slow_until_ == REST_OPEN) {
            // (the least time grows with each rest soon after another, up to eight seconds, for a place that is just too
            // much: looked away from, with a seventh of the time left, there is nothing to wait for)
            static const bool soon = !getenv("KF4_VITA_REST_SOON") || atoi(getenv("KF4_VITA_REST_SOON")) != 0;
            if ((vblanks_ >= rest_least_ && between_room(985)) || (soon && vblanks_ >= rest_began_ + 24 && between_room(850))) {
                slow_until_ = vblanks_ + 8; // (the frames held for their turn are let go meanwhile: flips_held)
                rest_ends_ = true;
            }
        } else if (rest_ends_ && vblanks_ >= slow_until_) {
            rest_ends_ = false;
            between_let_go(__atomic_load_n(&port_vita_late_us, __ATOMIC_RELAXED));
            pace_log("made again");
        }
    }

    // Whether the last frames' work, a picture between with each, took no more of their time than this (in thousandths).
    // The longest is left out: a texture first seen, a file's reading.
    bool between_room(uint32_t permille) const {
        if (pace_frame_ < PACE_FRAMES) {
            return false;
        }
        const PaceFrame *longest = &pace_frames_[0];
        uint64_t dma = 0, game = 0, vblanks = 0;
        for (const PaceFrame &f : pace_frames_) {
            dma += f.dma;
            game += f.game;
            vblanks += f.vblanks;
            if (uint64_t(f.dma) * longest->vblanks > uint64_t(longest->dma) * f.vblanks) {
                longest = &f;
            }
        }
        const uint64_t most = (vblanks - longest->vblanks) * 16683 * permille / 1000;
        return dma - longest->dma <= most && game - longest->game <= most;
    }

    // Whether the last frames took over 2.5% longer than their vblanks
    bool pace_slow() const {
        uint64_t us = 0, vblanks = 0;
        for (const PaceFrame &f : pace_frames_) {
            us += std::min(f.us, f.vblanks * 100000);
            vblanks += f.vblanks;
        }
        return us * 1000 > vblanks * 16683 * 1025;
    }

    // No pictures between from here on, for as many vblanks at least, and then until there is room for them
    void between_rest(uint64_t least) {
        least = std::max(least, slow_rest_);
        rest_least_ = vblanks_ + least;
        rest_began_ = vblanks_;
        slow_rest_ = std::min<uint64_t>(least * 2, 480);
        slow_until_ = REST_OPEN;
        rest_ends_ = false;
        slow_tried_ = 0;
        late_score_ = 0;
        counts_.between_slow_windows++;
        pace_log("rest");
    }

    // The game lets go of its lateness, as it does of what it waited for the screen (port/platform/kernel.c): the time it is
    // from has passed, and made up it would be a second or more with no picture between
    static void between_let_go(int late_us) {
        if (late_us > 0) {
            __atomic_fetch_add(&port_vita_screen_waited_us, uint32_t(late_us), __ATOMIC_RELAXED);
        }
    }

    // (KF4_VITA_BETWEEN_LOG: each rest's beginning and end, with the last frames' times)
    void pace_log(const char *what) const {
        static const bool log = getenv("KF4_VITA_BETWEEN_LOG") != nullptr;
        if (!log) {
            return;
        }
        double dma = 0, game = 0, us = 0, vblanks = 0;
        for (const PaceFrame &f : pace_frames_) {
            dma += f.dma, game += f.game, us += f.us, vblanks += f.vblanks;
        }
        vblanks = std::max(vblanks, 1.0) * 1000.0;
        fprintf(stderr, "[vita gs] vblank %llu: pictures between %s; the last frames, ms a vblank: %.1f, the DMA thread with "
                        "pictures between %.1f, the game %.1f; late by %.1f ms\n",
                (unsigned long long)vblanks_, what, us / vblanks, dma / vblanks, game / vblanks, double(port_vita_late_us) / 1000.0);
    }

    // Whether pictures between are being made: not in the rests the game's pace (between_pace) and the screen's
    // (between_vsync) call. KF4_VITA_BETWEEN_ALWAYS=1, for tests: whatever those say.
    // Whether the renderer is made for pictures between: always, unless KF4_VITA_BETWEEN=0, so that the frame rate (the
    // title's Frame Rate, --frame-rate) can change as the game runs; at 30 no frame's draws are kept, and none is made
    static bool between_old() {
        static const bool old = getenv("KF4_VITA_BETWEEN_OLD") != nullptr;
        return old;
    }

    static bool between_ready() {
        static const bool ready = !getenv("KF4_VITA_BETWEEN") || atoi(getenv("KF4_VITA_BETWEEN")) != 0;
        return ready;
    }

    // Whether pictures between are being made: not at Frame Rate 30, while they rest, or while no camera moves
    bool between_making() const { return port_frame_interp() && between_active() && !(held_still() || between_still_ >= 8); }

    bool between_active() const {
        static const bool always = getenv("KF4_VITA_BETWEEN_ALWAYS") != nullptr;
        return always || (vblanks_ >= slow_until_ && vblanks_ >= between_off_until_);
    }

    bool held_still() const {
        static const uint32_t from = getenv("KF4_VITA_EVEN_STILL") ? uint32_t(atoi(getenv("KF4_VITA_EVEN_STILL"))) : 1;
        return from != 0 && between_still_ >= from;
    }
    // (a frame that wants no picture between: it is held for its turn itself, and not only the one after it)
    void still_frame() {
        if (held_still()) {
            flips_held.store(true, std::memory_order_relaxed);
        }
    }

    // A vblank with pictures between. One drawn at the vblank before is put on the screen, unless the game has shown
    // its next frame since. Then, at the first vblank after a frame's chain (the frame is whole, in the buffer the
    // game does not show yet), the picture between the frame on the screen and that one is drawn.
    void between_vsync(int slot, bool flipped) {
        between_pace(flipped || rec_early_);
        if (!between_active()) {
            between_still_ = 0; // (a rest lets the frames go before it ends: flips_held)
        }
        if (between_ready_ >= 0) {
            if (!flipped) {
                show(between_[between_ready_]);
                counts_.between_shown++;
                hud_frames_ += hud_;
            }
            between_ready_ = -1;
        }
        if (tape_done_) {
            return;
        }
        if (tape_.empty()) {
            tape_done_ = true;
            between_still_ += between_active();
            still_frame();
            return;
        }
        if (open_ >= 0) { // (the frame's scene is still open: nothing more comes for it before the game's next frame)
            flush_prims();
            end_scene();
        }
        tape_done_ = true;
        // (nor is it whole while its world is still being drawn small)
        bool whole = !(split_open_ && split_slot_ == tape_slot_) && tape_slot_ != slot && !tape_bad_ && !tape_pause_ && tape_serial_ == cams_serial_;
        for (const auto &a : tape_arenas_) {
            whole = whole && arena_gen_[a.first] == a.second;
        }
        if (!whole) {
            counts_.between_bad += tape_moves_ != 0;
            return;
        }
        if (tape_moves_ == 0 || cams_cut_) {
            counts_.between_cuts += cams_cut_;
            between_still_ += tape_moves_ == 0;
            still_frame();
            return; // (no camera moved, or it jumped: the frames as they are)
        }
        if (between_still_ != 0) { // (one is wanted again: no frame is held from here on)
            between_still_ = 0;
            flips_held.store(false, std::memory_order_relaxed);
        }
        // Not when the screen is behind: two buffers queued for it besides this vblank's own. The chip then takes
        // longer over a frame and its picture than the game's frame lasts, and each picture more would hold the
        // game up: none for this frame, which lets the screen catch up by one. After 24 such in 64 frames, none for
        // the next 60 vblanks: the game's own frames, evenly, and then another try.
        static const bool always = getenv("KF4_VITA_BETWEEN_ALWAYS") != nullptr;
        between_frames_++;
        // Nor while the game is late by its clock: what the picture would take goes to the game, which has caught up a
        // frame or two later. (In the rooms too full for both the game ran at 70% of its speed with half the pictures
        // between: now it keeps its speed, at fewer pictures.) KF4_VITA_BETWEEN_LATE=0: as it was
        static const int late_most = getenv("KF4_VITA_BETWEEN_LATE") ? atoi(getenv("KF4_VITA_BETWEEN_LATE")) : 4000;
        // Late from before, with room for the picture now (up to the 2.5% over that is not slow): the lateness is let go
        // and the picture drawn. With no room, five frames without one in a row, or more than one in five for a while, are
        // a rest: the draws kept for pictures not drawn take up to 2 ms of each frame, which can hold a place under its
        // speed by themselves, and one picture left out here and there is seen as shaking. (pace_by_room)
        const int late_us = __atomic_load_n(&port_vita_late_us, __ATOMIC_RELAXED);
        if (late_most && !always && !port_options.fast && late_us > late_most) {
            if (!pace_by_room() || !port_vita_lets_go() || !between_room(1025)) {
                counts_.between_hurried++;
                if (pace_by_room() && (late_score_ += 4) >= 20) {
                    between_rest(0);
                }
                return;
            }
            between_let_go(late_us);
        } else if (late_score_ > 0) {
            late_score_--;
        }
        if (display_queued.load() - (flipped ? 1 : 0) >= 2 && !always) {
            counts_.between_behind++;
            if (between_frames_ - between_behind_from_ > 64) {
                between_behind_from_ = between_frames_;
                between_behind_count_ = 0;
            }
            if (++between_behind_count_ >= (between_old() ? 4 : 24)) {
                between_off_until_ = vblanks_ + (between_old() ? 240 : 60);
                between_behind_count_ = 0;
                counts_.between_rests++;
            }
            return;
        }
        // (the one of the two buffers that is not on the screen, nor queued for it: the other was the last picture's)
        int b = between_last_ ^ 1;
        if (on_screen[between_[b].phys].load() > 0) {
            b ^= 1;
            if (on_screen[between_[b].phys].load() > 0) {
                counts_.between_late++; // (the screen is two pictures behind)
                return;
            }
        }
        between_last_ = b;
        // (KF4_VITA_BETWEEN_LOG=N: the cameras of 12 pictures from the Nth)
        static const uint64_t log_from = getenv("KF4_VITA_BETWEEN_LOG") ? strtoull(getenv("KF4_VITA_BETWEEN_LOG"), nullptr, 0) : 0;
        if (log_from && counts_.between_drawn + 1 >= log_from && counts_.between_drawn + 1 < log_from + 12) {
            fprintf(stderr, "[vita gs] vblank %llu, picture between %llu: frame %u in buffer %d, shown %d, %u moves\n",
                    (unsigned long long)vblanks_, (unsigned long long)counts_.between_drawn + 1, cams_serial_, tape_slot_, slot,
                    tape_moves_);
            for (size_t i = 0; i < tape_cams_.size(); i++) {
                const TapeCamera &c = tape_cams_[i];
                if (!c.known) {
                    continue;
                }
                bool proper = false;
                const InterpCamera now = interp_of(c.cam, proper);
                fprintf(stderr, "[vita gs]   camera %u: mode %d, projection %d, %s; eye %.1f %.1f %.1f, looks %.3f %.3f %.3f", unsigned(i),
                        int(c.cam.mode), int(c.cam.projection), c.moves ? "moves" : "still", now.eye[0], now.eye[1], now.eye[2],
                        now.r[2][0], now.r[2][1], now.r[2][2]);
                if (c.from >= 0) {
                    const InterpCamera was = interp_of(prev_cams_[c.from].cam, proper);
                    fprintf(stderr, "; before: mode %d, eye %.1f %.1f %.1f, looks %.3f %.3f %.3f", int(prev_cams_[c.from].cam.mode), was.eye[0],
                            was.eye[1], was.eye[2], was.r[2][0], was.r[2][1], was.r[2][2]);
                }
                fprintf(stderr, "\n");
            }
        }
        Stage stage(ST_BETWEEN);
        // (KF4_VITA_GPU_TIME=1, a measurement that slows the run: how long the chip takes to draw a picture. The
        // frame's scenes are waited for, then the picture between's, which is the frame's draws again.)
        static const bool gpu_time = getenv("KF4_VITA_GPU_TIME") != nullptr;
        if (gpu_time) {
            const uint64_t from = now_us();
            sceGxmFinish(context_);
            counts_.us_gpu_frame_left += now_us() - from;
            const uint64_t again = now_us();
            sceGxmFinish(context_);
            counts_.us_gpu_idle += now_us() - again;
        }
        const uint64_t t0 = now_us();
        cameras_at(0.5);
        Screen &sc = between_[b];
        resize(sc, whole_size() ? screens_[tape_slot_].size : 0); // (KF4_VITA_SIZE_WHOLE: drawn at its frame's size)
        Screen *into = &sc;
        sc.world = whole_size() ? sc.size : tape_world_size_;
        if (tape_split_ && world_[1].pixels) { // (its world drawn smaller as the frame's was, then the rest over it)
            resize(world_[1], tape_world_size_);
            into = &world_[1];
            between_into_ = &sc;
        }
        static const uint64_t profile_at = getenv("KF4_VITA_BETWEEN_PROFILE") ? strtoull(getenv("KF4_VITA_BETWEEN_PROFILE"), nullptr, 0) : 0;
        if (profile_at && counts_.between_drawn + 1 == profile_at) {
            tape_profile(sc);
        }
        checked(sceGxmBeginScene(context_, 0, targets_[into->size], nullptr, nullptr, nullptr, &into->surface, &between_depth_),
                "sceGxmBeginScene (a picture between)");
        sceGxmSetFrontVisibilityTestEnable(context_, SCE_GXM_VISIBILITY_TEST_DISABLED);
        sceGxmSetViewport(context_, into->vx + into->vw / 2.0f, into->vw / 2.0f, float(into->h) / 2.0f, -(float(into->h) / 2.0f), 0.5f, 0.5f);
        sceGxmSetCullMode(context_, SCE_GXM_CULL_NONE);
        static const bool empty = getenv("KF4_VITA_BETWEEN_EMPTY") != nullptr; // (a test: a scene of nothing)
        if (!empty) {
            tape_play();
        }
        if (between_into_) {
            between_split(); // (no mark on the tape: the world scaled up at its end)
        }
        between_serial_++;
        SceGxmNotification n = {&notify_[BETWEEN_NOTIFY], between_serial_};
        SceGxmNotification vertices = {&notify_[FLOW_NOTIFY + BETWEEN_NOTIFY], between_serial_};
        if (checked(sceGxmEndScene(context_, flow.events ? &vertices : nullptr, &n), "sceGxmEndScene (a picture between)") < 0) {
            between_serial_--; // (never begun, as in end_scene: no picture)
            sc.done_any = false;
            counts_.scenes_refused++;
            return;
        }
        for (const auto &a : tape_arenas_) {
            between_reads_[a.first] = true;
            between_read_serial_[a.first] = between_serial_;
        }
        sc.done_slot = BETWEEN_NOTIFY;
        sc.done_serial = between_serial_;
        sc.done_any = true;
        between_ready_ = b;
        if (gpu_time) {
            const uint64_t from = now_us();
            while (notify_[BETWEEN_NOTIFY] != between_serial_ && now_us() - from < 200000) {
                sceKernelDelayThread(50);
            }
            counts_.us_gpu_between += now_us() - from;
            const uint64_t again = now_us();
            sceGxmFinish(context_);
            counts_.us_gpu_idle2 += now_us() - again;
        }
        flow.note("picture between drawn", sc.phys);
        counts_.between_drawn++;
        counts_.between_words += tape_.size();
        between_us_ = uint32_t(now_us() - t0);
        counts_.us_between += between_us_;
    }

    // ---- The GIF's primitives -------------------------------------------------------------------------
    // A sprite that reads the frame it is drawn into, texel for pixel (within a pixel at both corners), with the
    // texture's colour times the vertex's (TFX 0) and an alpha of 128: the frame times a colour (add_primitive)
    bool frame_times_colour(const GsRegisterFile &r, const GifPrimitive &p) const {
        if (p.vertex_count != 2) {
            return false;
        }
        const uint32_t c = bits(p.prim, 9, 1);
        const uint64_t tex0 = r.reg[gs_reg::tex0_1 + c], frame = r.reg[gs_reg::frame_1 + c], off = r.reg[gs_reg::xyoffset_1 + c];
        if (bits(tex0, 0, 14) != bits(frame, 0, 9) * 32 || bits(tex0, 14, 6) != bits(frame, 16, 6) ||
            bits(tex0, 20, 6) != bits(frame, 24, 6) || bits(tex0, 35, 2) != 0 || (p.vertices[1].rgba >> 24) != 0x80) {
            return false;
        }
        const bool fst = bits(p.prim, 8, 1) != 0;
        const float tw = float(1u << bits(tex0, 26, 4)), th = float(1u << bits(tex0, 30, 4));
        for (uint32_t i = 0; i < 2; i++) {
            const GifVertex &v = p.vertices[i];
            const float px = (float(v.x) - float(bits(off, 0, 16))) / 16.0f, py = (float(v.y) - float(bits(off, 32, 16))) / 16.0f;
            const float tx = fst ? float(v.u) / 16.0f : v.s / v.q * tw, ty = fst ? float(v.v) / 16.0f : v.t / v.q * th;
            if (!(fabsf(tx - px) <= 1.0f && fabsf(ty - py) <= 1.0f)) {
                return false;
            }
        }
        return true;
    }

    void add_primitive(const GifPrimitive &p) {
        Stage stage(ST_PRIMS);
        if (p.shape != PrimitiveShape::triangle && p.shape != PrimitiveShape::sprite) {
            counts_.points_lines++;
            return;
        }
        if (pass_skip_) {
            return;
        }
        const GsRegisterFile &r = front_.registers();
        // (the menus' brightness, Menu_DrawBrightness at the end of each field: a sprite of the frame drawn over itself
        // texel for pixel times a grey, with no blend. The frame read meant a copy of it and its scene begun again,
        // every field; it is the product below, and nothing at 128. KF4_VITA_SELF_PRODUCT=0, a test: as before)
        static const bool self_on = !getenv("KF4_VITA_SELF_PRODUCT") || atoi(getenv("KF4_VITA_SELF_PRODUCT")) != 0;
        const bool self = self_on && !pass_ && p.shape == PrimitiveShape::sprite && (p.prim & 0x50) == 0x10 &&
                          frame_times_colour(r, p);
        if (self || self_last_) {
            state_changed(); // (its set-up is its own, and the next draw's is not)
        }
        self_last_ = self;
        if (self) {
            const uint32_t rgba = p.vertices[p.vertex_count - 1].rgba;
            if ((rgba & 0xFFFFFF) == 0x808080) {
                counts_.self_products_none++;
                return;
            }
            counts_.self_products++;
        }
        // (the brightness and the tint, draw_pass: the frame times the sprite's colour over 128, with no texture read)
        const bool product = pass_ == RD_PASS_SCALE || self;
        const uint32_t prim = product ? p.prim & ~0x10u : p.prim;
        uint32_t c = bits(prim, 9, 1);
        uint32_t cols = 0, rows = 0;
        bool textured = bits(prim, 4, 1) != 0, fst = bits(prim, 8, 1) != 0;
        if (textured && fst) {
            // (the texels a primitive with UVs reads: for a texture of which only part was uploaded)
            for (uint32_t i = 0; i < p.vertex_count; i++) {
                cols = std::max(cols, (uint32_t(p.vertices[i].u) + 15u) >> 4);
                rows = std::max(rows, (uint32_t(p.vertices[i].v) + 15u) >> 4);
            }
        }
        if (prim_state_ && (prim & 0x7F8) != prim_bits_) {
            state_changed();
        }
        if (prim_state_ && textured && fst && (cols > prim_cols_ || rows > prim_rows_)) {
            state_changed();
        }
        if (!prim_state_) {
            uint64_t tex0 = r.reg[gs_reg::tex0_1 + c];
            prim_bits_ = prim & 0x7F8;
            // (a part read: rounded up, so that the next primitives of a sheet of pictures fit the same texture)
            prim_cols_ = fst ? std::min((cols + 63u) & ~63u, 1u << std::min(bits(tex0, 26, 4), 10u)) : 0;
            prim_rows_ = fst ? std::min((rows + 63u) & ~63u, 1u << std::min(bits(tex0, 30, 4), 10u)) : 0;
            redrawn(r, c, p);
            make_setup(r, prim, false, 0, 0, prim_setup_);
            if (!prim_setup_.draw && textured && fst && prim_setup_.screen >= 0 && !prim_setup_.texture) {
                make_setup(r, prim, false, prim_cols_, prim_rows_, prim_setup_);
            } else {
                prim_cols_ = prim_rows_ = 0xFFFFFFFFu;
            }
            if (product && prim_setup_.draw) { // (2 Cs Cd: the frame times the colour over 127.5)
                prim_setup_.blend = blend_of(SCE_GXM_BLEND_FUNC_ADD, SCE_GXM_BLEND_FACTOR_DST_COLOR, SCE_GXM_BLEND_FACTOR_SRC_COLOR,
                                             SCE_GXM_COLOR_MASK_R | SCE_GXM_COLOR_MASK_G | SCE_GXM_COLOR_MASK_B);
                prim_setup_.variant = 0;
            }
            prim_state_ = true;
            prim_first_ = nullptr;
            prim_count_ = 0;
        }
        const Setup &s = prim_setup_;
        if (!s.draw) {
            return;
        }
        uint32_t n = p.shape == PrimitiveShape::sprite ? 6 : 3;
        if (prim_count_ + n > 32760) {
            flush_prims();
        }
        if (!prim_first_) {
            // A batch's first primitive. The chip draws one scene at a time, and a scene left and taken up again costs
            // a whole frame's load and store. So a batch for a buffer whose scene is not open is kept when drawing it
            // now would cut a frame's scene in two: one for a small buffer of the game's (a scrolling texture's, which
            // the game draws in the middle of the world's draws) while a frame's scene is open, drawn when that
            // scene ends, so that the frame's draws after it read what it held a frame before; and one for a frame
            // while no scene is open (the clear a frame starts with, before the game draws those small buffers),
            // drawn when the frame's scene begins.
            prim_held_ = false;
            if (open_ != s.screen) {
                // (but not for the frame being drawn, whose scene was ended for a copy of it: under water the grid,
                // the tint and the HUD that follow are the frame's own. Kept, they were drawn when the next frame
                // was, which began before this one was shown, over the one that still was.)
                if (small_target(s.screen) ? open_ >= 0 && !small_target(open_) : open_ < 0 && s.screen != frame_slot_) {
                    prim_held_ = hold_.base != nullptr;
                }
                if (prim_held_ && !screens_[s.screen].stale) { // (stale: this frame's draws go on reading the one before it)
                    drawn_into(s.screen);
                }
                if (!prim_held_) {
                    if (open_ >= 0) {
                        end_scene();
                    }
                    begin_scene(s.screen); // (the scene first: its memory for the primitives' vertices is the scene's)
                }
            }
        }
        uint8_t *v = static_cast<uint8_t *>(prim_held_ ? hold_.take(n * PRIM_VERTEX, 4) : take_prims(n * PRIM_VERTEX, 4));
        if (!v && prim_held_) {
            // (the memory for kept batches is full: this buffer's drawn now)
            flush_prims();
            if (open_ >= 0) {
                end_scene();
            }
            begin_scene(s.screen);
            prim_held_ = false;
            v = static_cast<uint8_t *>(take_prims(n * PRIM_VERTEX, 4));
        }
        if (!v || (prim_first_ && v != prim_first_ + size_t(prim_count_) * PRIM_VERTEX)) {
            flush_prims();
            if (!v) {
                return; // (the scene's memory for primitives is full)
            }
        }
        if (!prim_first_) {
            prim_first_ = v;
        }
        bool smooth = bits(prim, 3, 1) != 0 && p.shape == PrimitiveShape::triangle;
        const GifVertex &last = p.vertices[p.vertex_count - 1];
        static const bool z32_steps = !getenv("KF4_VITA_GS_Z32") || atoi(getenv("KF4_VITA_GS_Z32")) != 0; // (0: as it was)
        // The frame's first row and column (edges() has why they are left out): what starts at the frame's own corner,
        // a screen pass, a fade, the under-water picture's grid, is drawn from half a pixel of the GS's before it,
        // which covers them. A picture of the frame read by it is read from as much before.
        const bool surface = textured && s.texture && (s.variant & F_SURF);
        // (the set-up's numbers once a primitive, not at each corner: the vertices' stores may be the set-up's, to the
        // compiler, so it reads them and divides again after each)
        const float ofx = s.ofx, ofy = s.ofy, to_x = 2.0f / s.gw, to_y = 2.0f / s.gh, zmax = s.zmax;
        const bool on_screen = s.screen < SCREENS, z32 = z32_steps && s.zmax > 16777215.0f;
        const float half_u = surface ? 0.5f * s.texture->ux : 0.0f, half_v = surface ? 0.5f * s.texture->uy : 0.0f;
        auto put = [&](const GifVertex &g, float xg, float yg, float tu, float tv) {
            float f[7];
            if (on_screen && xg == ofx) {
                xg -= 0.5f;
                tu -= half_u;
            }
            if (on_screen && yg == ofy) {
                yg -= 0.5f;
                tv -= half_v;
            }
            float w = 1.0f;
            if (p.shape == PrimitiveShape::triangle && textured && !fst && g.q > 0.0f && std::isfinite(g.q)) {
                w = 1.0f / g.q;
            }
            float z = std::min(float(p.shape == PrimitiveShape::sprite ? last.z : g.z), zmax);
            f[0] = ((xg - ofx + 0.5f) * to_x - 1.0f) * w;
            f[1] = (1.0f - (yg - ofy + 0.5f) * to_y) * w;
            f[2] = (z / zmax * 2.0f - 1.0f) * w;
            if (z32) {
                // A depth of 32 bits (the title's and the menus' screens; the game's own is of 16). The chip's depth
                // has 2^24 steps here, so a Z under 256 was the same step as 0: the menus draw their backdrop at Z 1
                // and its shade at Z 2 with a test of "greater than", over a depth cleared to 0, and neither passed.
                // So the steps are not spread evenly: a Z under 4096 has a step of its own, the others share what
                // is left, still in their order.
                const uint32_t zi = p.shape == PrimitiveShape::sprite ? last.z : g.z;
                const double step = zi < 4096u ? double(zi) : 4096.0 + double(zi - 4096u) * (16773119.0 / 4294963199.0);
                f[2] = (float(uint32_t(step)) * (1.0f / 8388608.0f) - 1.0f) * w; // (a whole number of steps: floor, as step >= 0)
            }
            f[3] = w;
            f[4] = tu;
            f[5] = tv;
            f[6] = float(p.shape == PrimitiveShape::sprite ? last.fog : g.fog) / 255.0f;
            memcpy(v, f, sizeof(f));
            uint32_t rgba = smooth ? g.rgba : last.rgba;
            memcpy(v + 28, &rgba, 4);
            if (water_moves_) { // (the primitives' memory is slow to read back)
                water_corners_.resize(water_corners_.size() + PRIM_VERTEX);
                memcpy(water_corners_.data() + water_corners_.size() - PRIM_VERTEX, f, sizeof(f));
                memcpy(water_corners_.data() + water_corners_.size() - 4, &rgba, 4);
            }
            v += PRIM_VERTEX;
        };
        // A frame read with no filter from whole texels (the under-water grid, the menus' backdrop): the GS takes
        // texel n for pixel n. The corner of pixel n is drawn half a pixel of the GS's on (f[0] below), so the
        // texel's is too: without it what was read came a Vita's pixel late, and the picture moved down and to the
        // right by one each time it was read.
        auto half = [&](float &tu, float &tv) {
            if (!surface || !s.texture->nearest) {
                return;
            }
            const float u = (tu - s.texture->ox) / s.texture->ux, t = (tv - s.texture->oy) / s.texture->uy;
            tu += std::fabs(u - std::round(u)) < 0.03f ? 0.5f * s.texture->ux : 0.0f;
            tv += std::fabs(t - std::round(t)) < 0.03f ? 0.5f * s.texture->uy : 0.0f;
        };
        auto tex = [&](const GifVertex &g, float &tu, float &tv) {
            tu = tv = 0.0f;
            if (!textured || !s.texture) {
                return;
            }
            if (fst) {
                tu = float(g.u) / 16.0f * s.texture->ux + s.texture->ox;
                tv = float(g.v) / 16.0f * s.texture->uy + s.texture->oy;
            } else {
                float q = g.q != 0.0f && std::isfinite(g.q) ? g.q : 1.0f;
                tu = g.s / q * s.texture->sx + s.texture->ox;
                tv = g.t / q * s.texture->sy + s.texture->oy;
            }
            half(tu, tv);
        };
        if (p.shape == PrimitiveShape::triangle) {
            for (int i = 0; i < 3; i++) {
                float tu, tv;
                tex(p.vertices[i], tu, tv);
                put(p.vertices[i], float(p.vertices[i].x) / 16.0f, float(p.vertices[i].y) / 16.0f, tu, tv);
            }
        } else {
            const GifVertex &a = p.vertices[0], &b = p.vertices[1];
            float x0 = float(a.x) / 16.0f, y0 = float(a.y) / 16.0f, x1 = float(b.x) / 16.0f, y1 = float(b.y) / 16.0f;
            float u0, v0, u1, v1;
            tex(a, u0, v0);
            tex(b, u1, v1);
            if (!fst && textured && s.texture) { // (a sprite's S and T go by the second corner's Q)
                float q = b.q != 0.0f && std::isfinite(b.q) ? b.q : 1.0f;
                u0 = a.s / q * s.texture->sx + s.texture->ox;
                v0 = a.t / q * s.texture->sy + s.texture->oy;
                half(u0, v0);
            }
            put(b, x0, y0, u0, v0);
            put(b, x1, y0, u1, v0);
            put(b, x0, y1, u0, v1);
            put(b, x1, y0, u1, v0);
            put(b, x1, y1, u1, v1);
            put(b, x0, y1, u0, v1);
        }
        prim_count_ += n;
        counts_.prims++;
    }

    // ---- The small effects, drawn together --------------------------------------------------------------------
    // A cloud of spores, sparks or embers is some hundreds of models of a few triangles, each a draw of the game's with
    // a matrix and a colour of its own: 10 to 15 us of the CPU's each. Those that follow one another are placed and lit
    // here and wait, one mesh for each set-up, until something else is drawn or a register written outside them
    // (flush_prims). In their order, but that where all that wait only add light (no depth written, the frame's colour
    // whole), which of them comes first shows nowhere, and one may join any of them.
    struct EffectVertex {
        float pos[4], st[2];
        uint8_t col[4];
    };
    struct EffectGroup {
        Setup s;
        Bound texture; // (s.texture's, as it was: an upload may come before they are drawn)
        float fog[2];
        bool adds;
        std::vector<EffectVertex> vertices;
    };
    static constexpr uint32_t EFFECT_GROUPS = 16, EFFECT_MOST = 96, EFFECT_VERTICES = 12288;

    static bool only_adds(const Setup &s) {
        return !s.zwrite && s.stencil == 0 && (s.blend >> 4 & 0xF) == SCE_GXM_BLEND_FUNC_ADD &&
               (s.blend >> 12 & 0xF) == SCE_GXM_BLEND_FACTOR_ONE && (s.blend >> 8 & 0xF) != SCE_GXM_BLEND_FACTOR_DST_COLOR &&
               (s.blend >> 8 & 0xF) != SCE_GXM_BLEND_FACTOR_DST_ALPHA && (s.blend >> 8 & 0xF) != SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    }

    static bool same_setup(const EffectGroup &g, const Setup &s, const float *fog) {
        const Setup &a = g.s;
        return a.screen == s.screen && a.variant == s.variant && a.blend == s.blend && a.zfunc == s.zfunc && a.zwrite == s.zwrite &&
               a.zmax == s.zmax && a.ofx == s.ofx && a.ofy == s.ofy && a.gw == s.gw && a.gh == s.gh &&
               (a.texture != nullptr) == (s.texture != nullptr) && memcmp(a.alpha, s.alpha, sizeof(a.alpha)) == 0 &&
               memcmp(a.fogcol, s.fogcol, sizeof(a.fogcol)) == 0 && memcmp(g.fog, fog, sizeof(g.fog)) == 0 &&
               (!s.texture || (g.texture.sx == s.texture->sx && g.texture.sy == s.texture->sy &&
                               memcmp(&g.texture.texture, &s.texture->texture, sizeof(SceGxmTexture)) == 0));
    }

    // A run of an effect's mesh put with those that wait. False: drawn by itself (with those that wait drawn first)
    bool effect_waits(const RdMeshData &m, const Run &run, size_t end, const RdDraw &d, const Setup &s, const float *ws, bool moves) {
        uint32_t corners = 0;
        for (size_t b = run.batch; b < end; b++) {
            corners += uint32_t(m.batches[b].triangles.size());
        }
        if (!s.draw || (s.variant & F_SURF) || s.stencil != 0 || corners > EFFECT_MOST * 3) {
            return false;
        }
        if (effects_waiting_ != 0 && (effects_waiting_ + corners > EFFECT_VERTICES || effects_camera_ != d.camera ||
                                      effects_move_ != moves || memcmp(effects_ws_, ws, sizeof(effects_ws_)) != 0)) {
            effects_flush();
        }
        const bool adds = only_adds(s);
        EffectGroup *into = nullptr;
        for (uint32_t i = effect_groups_used_; i-- > 0;) {
            EffectGroup &g = effect_groups_[i];
            if (same_setup(g, s, fog_ab_)) {
                into = &g;
                break;
            }
            if (!adds || !g.adds) { // (one that covers: none may go before it, nor it before another)
                break;
            }
        }
        if (!into) {
            if (effect_groups_used_ == EFFECT_GROUPS) {
                effects_flush();
            }
            into = &effect_groups_[effect_groups_used_++];
            into->s = s;
            into->texture = s.texture ? *s.texture : Bound();
            into->s.texture = s.texture ? &into->texture : nullptr;
            memcpy(into->fog, fog_ab_, sizeof(into->fog));
            into->adds = adds;
            into->vertices.clear();
        }
        if (effects_waiting_ == 0) {
            memcpy(effects_ws_, ws, sizeof(effects_ws_));
            effects_camera_ = d.camera;
            effects_move_ = moves;
        }
        const float *model = &d.model[0][0];
        float ld[16];
        moved(&d.light_dir[0][0], model, ld);
        const float *tint = d.colour[0];
        uint8_t col[4] = {0, 0, 0, uint8_t(std::min(std::max(tint[3], 0.0f), 255.0f) + 0.5f)};
        int32_t normal[3] = {0x7FFFFFFF, 0, 0}; // (what col was made for: most of these models are flat)
        EffectVertex placed[256];
        const size_t had = into->vertices.size();
        into->vertices.resize(had + corners);
        EffectVertex *out = into->vertices.data() + had;
        for (size_t bi = run.batch; bi < end; bi++) {
            const RdBatch &b = m.batches[bi];
            const uint32_t n = std::min<uint32_t>(b.count, 256);
            for (uint32_t k = 0; k < n; k++) {
                int32_t room[16];
                const int32_t *v = m.vertices.words(size_t(b.first + k) * 16, 16, room);
                EffectVertex &o = placed[k];
                const float x = float(v[0]), y = float(v[1]), z = float(v[2]), w = float(v[3]);
                for (int i = 0; i < 4; i++) {
                    o.pos[i] = model[i] * x + model[4 + i] * y + model[8 + i] * z + model[12 + i] * w;
                }
                o.st[0] = float(v[8]);
                o.st[1] = float(v[9]);
                if (v[4] != normal[0] || v[5] != normal[1] || v[6] != normal[2]) {
                    memcpy(normal, v + 4, sizeof(normal));
                    const float nx = float(v[4]) * (1.0f / 4096.0f), ny = float(v[5]) * (1.0f / 4096.0f), nz = float(v[6]) * (1.0f / 4096.0f);
                    float lit[3] = {d.light_col[3][0], d.light_col[3][1], d.light_col[3][2]};
                    for (int l = 0; l < 3; l++) {
                        const float dot = ld[l] * nx + ld[4 + l] * ny + ld[8 + l] * nz;
                        if (dot > 0.0f) {
                            for (int i = 0; i < 3; i++) {
                                lit[i] += d.light_col[l][i] * dot;
                            }
                        }
                    }
                    for (int i = 0; i < 3; i++) {
                        col[i] = uint8_t(std::min(std::max(lit[i] * tint[i], 0.0f), 255.0f) + 0.5f);
                    }
                }
                memcpy(o.col, col, 4);
            }
            const uint8_t *corner = b.triangles.data();
            for (size_t t = b.triangles.size(); t != 0; t--) {
                *out++ = placed[*corner++];
            }
        }
        effects_waiting_ += corners;
        counts_.effects_together++;
        return true;
    }

    void effects_flush() {
        if (effects_waiting_ == 0) {
            return;
        }
        Stage stage(ST_PRIMS);
        const uint32_t groups = effect_groups_used_;
        effects_waiting_ = 0; // (first: what follows may end a scene, which asks for this)
        effect_groups_used_ = 0;
        const float fog_was[2] = {fog_ab_[0], fog_ab_[1]};
        for (uint32_t i = 0; i < groups; i++) {
            EffectGroup &g = effect_groups_[i];
            const Setup &s = g.s;
            fog_ab_[0] = g.fog[0];
            fog_ab_[1] = g.fog[1];
            if (!apply(s, effect_program_, 1)) {
                continue;
            }
            // (after apply: the scene it begins has a memory of its own)
            const uint32_t bytes = uint32_t(g.vertices.size() * sizeof(EffectVertex));
            uint8_t *v = static_cast<uint8_t *>(take_prims(bytes, 16));
            if (!v) {
                counts_.effects_lost++;
                continue;
            }
            copy_to_chip(v, reinterpret_cast<const uint8_t *>(g.vertices.data()), bytes);
            const float ax = -(s.ofx - 0.5f) * (2.0f / s.gw) - 1.0f, ay = -(s.ofy - 0.5f) * (2.0f / s.gh) - 1.0f;
            float rows[4][4], tex[4] = {s.texture ? s.texture->sx / 4096.0f : 0.0f, s.texture ? s.texture->sy / 4096.0f : 0.0f, 0.0f, 0.0f};
            for (int col = 0; col < 4; col++) {
                const float *m = &effects_ws_[col * 4];
                rows[0][col] = m[0] * (2.0f / s.gw) + m[3] * ax;
                rows[1][col] = -(m[1] * (2.0f / s.gh) + m[3] * ay);
                rows[2][col] = m[2] * (2.0f / s.zmax) - m[3];
                rows[3][col] = m[3];
            }
            void *buffer = nullptr;
            checked(sceGxmReserveVertexDefaultUniformBuffer(context_, &buffer), "sceGxmReserveVertexDefaultUniformBuffer");
            tape_1(T_RESERVE_V);
            for (int row = 0; row < 4; row++) {
                set(buffer, effect_program_.m[row], 4, rows[row]);
            }
            set(buffer, effect_program_.tex, 4, tex);
            set(buffer, effect_program_.fogab, 4, fog_ab_);
            if (effects_move_) {
                tape_move(effect_program_, effects_camera_, s, effects_ws_, nullptr, false, false);
            }
            stream(v);
            checked(draw_call(prim_indices_, uint32_t(g.vertices.size())), "sceGxmDraw (effects together)");
            counts_.runs++;
            counts_.effect_groups++;
        }
        vertex_uniforms_ = false;
        fog_ab_[0] = fog_was[0];
        fog_ab_[1] = fog_was[1];
    }

    // The reflection's water in a picture between. Its strips are placed on the CPU, on the screen: left where they are,
    // the water stood still in every other picture while the walls around it moved, and shook from side to side as the
    // camera walked or turned. A corner's place on the screen and its depth are enough to move it: the same move as the
    // models' (T_MOVE), of the screen's space. The mirror image is the frame's still, so S and T say where in it to
    // look: what is mirrored is farther off than the water's surface, and moves less across the screen than the
    // surface does; taken as twice as far (water_depth_).
    void water_move(const RdCamera &cam, const TapeCamera &tc) {
        static const char *const off = getenv("KF4_VITA_BETWEEN_WATER");
        static const float depth = getenv("KF4_VITA_BETWEEN_WATER_DEPTH") ? float(atof(getenv("KF4_VITA_BETWEEN_WATER_DEPTH"))) : 2.0f;
        water_moves_ = false;
        if ((off && atoi(off) == 0) || tc.from < 0 || size_t(tc.from) >= prev_cams_.size()) {
            return;
        }
        bool proper = false;
        const InterpCamera a = interp_of(prev_cams_[tc.from].cam, proper), b = interp_of(cam, proper);
        const InterpCamera m = interp_camera_between(&a, &b, 0.5);
        const float *const screen = &cam.screen[0][0];
        if (screen[11] == 0.0f || !screen_move_exact(cam, m, water_at_)) {
            return;
        }
        water_far_ = double(screen[10]) / double(screen[11]); // (the depth of what is without end far: Z there is this and more by 1 / w)
        water_nearer_ = 1.0 / std::max(double(depth), 1.0);
        water_moves_ = true;
        water_corners_.clear();
    }

    const uint8_t *water_between(uint32_t count, const Setup &s) {
        const size_t bytes = size_t(count) * PRIM_VERTEX;
        const bool whole = water_corners_.size() == bytes;
        uint8_t *out = whole ? static_cast<uint8_t *>(take_prims(uint32_t(bytes), 4)) : nullptr;
        if (!out) {
            water_corners_.clear();
            return nullptr;
        }
        // (the chip's clip space to the GS's screen: X = cx sx + ox and so on, w 1)
        const double sx = s.gw * 0.5, sy = -s.gh * 0.5, sz = s.zmax * 0.5;
        const double ox = double(s.ofx) - 0.5 + s.gw * 0.5, oy = double(s.ofy) - 0.5 + s.gh * 0.5, oz = s.zmax * 0.5;
        const double p[16] = {sx, 0, 0, 0, 0, sy, 0, 0, 0, 0, sz, 0, ox, oy, oz, 1};
        const double back[16] = {1 / sx, 0, 0, 0, 0, 1 / sy, 0, 0, 0, 0, 1 / sz, 0, -ox / sx, -oy / sy, -oz / sz, 1};
        double t[16], md[16];
        mul4(t, water_at_, p);
        mul4(md, back, t);
        float m[16];
        for (int i = 0; i < 16; i++) {
            m[i] = float(md[i]);
        }
        const float far_z = float((water_far_ - oz) / sz), nearer = float(water_nearer_);
        const float to_u = s.texture ? s.texture->sx * s.gw / (2.0f * 640.0f) : 0.0f;
        const float to_v = s.texture ? -s.texture->sy * s.gh / (2.0f * 448.0f) : 0.0f;
        for (size_t i = 0; i < bytes; i += 3 * PRIM_VERTEX) {
            float f[3][8];
            memcpy(f, water_corners_.data() + i, sizeof(f));
            bool behind = false;
            for (auto &c : f) {
                const float over = 1.0f / c[3], x = c[0] * over, y = c[1] * over, z = c[2] * over;
                const float px = m[0] * x + m[4] * y + m[12], py = m[1] * x + m[5] * y + m[13], pw = m[3] * x + m[7] * y + m[15];
                const float w = pw + m[11] * z;
                const float zd = far_z + (z - far_z) * nearer, wd = pw + m[11] * zd;
                if (!(w > 0.1f) || !(wd > 0.1f)) {
                    behind = true;
                    break;
                }
                const float qx = (px + m[8] * z) / w, qy = (py + m[9] * z) / w;
                c[4] += (qx - (px + m[8] * zd) / wd) * to_u;
                c[5] += (qy - (py + m[9] * zd) / wd) * to_v;
                c[0] = qx * c[3];
                c[1] = qy * c[3];
                c[2] = (m[2] * x + m[6] * y + m[10] * z + m[14]) / w * c[3];
            }
            if (behind) { // (past the eye by then: no triangle)
                for (auto &c : f) {
                    c[0] = c[1] = c[2] = 0.0f;
                    c[3] = 1.0f;
                }
            }
            memcpy(out + i, f, sizeof(f));
        }
        water_corners_.clear();
        return out;
    }

    void flush_prims() {
        if (!in_effect_) {
            effects_flush();
        }
        Stage stage(ST_PRIMS);
        if (!prim_first_ || prim_count_ == 0) {
            prim_first_ = nullptr;
            prim_count_ = 0;
            return;
        }
        const uint8_t *first = prim_first_;
        uint32_t count = prim_count_;
        prim_first_ = nullptr;
        prim_count_ = 0;
        struct Timed {
            uint64_t &into, t0;
            bool on;
            ~Timed() { into += on ? now_us() - t0 : 0; }
        } timed{feed_parts_[1], times_every_ ? now_us() : 0, times_every_ != 0};
        if (prim_held_) {
            Held h = {prim_setup_.screen, prim_setup_, Bound(), prim_setup_.texture != nullptr, uint32_t(first - hold_.base), count};
            if (h.textured) {
                h.bound = *prim_setup_.texture;
            }
            h.setup.texture = nullptr;
            held_.push_back(h);
            counts_.held++;
            return;
        }
        if (!water_batches_.empty() && open_ == prim_setup_.screen && prim_setup_.zwrite &&
            prim_setup_.zfunc == SCE_GXM_DEPTH_FUNC_ALWAYS) {
            // (a draw that writes its depth whatever is there, as the depth cleared before the arm is drawn
            // (GsDraw_ClearDepth): whether the water is seen is asked before it, of the world's depth. Asked at the
            // scene's end it was asked of the cleared depth, and the answer was all of it or none by the strips' Z
            // against the clear's: the reflection was left out with its water in front of the eye, or drawn behind
            // a wall, and flickered between the two as the camera moved)
            tape_pause(1);
            vis_draw();
            tape_resume(1);
        }
        if (open_ != prim_setup_.screen || !apply(prim_setup_, prim_program_, 0)) {
            return;
        }
        const uint8_t *then = water_moves_ && tape_open_ && !tape_pause_ ? water_between(count, prim_setup_) : nullptr;
        if (then) {
            sceGxmSetVertexStream(context_, 0, first);
            tape_2(T_STREAM, then); // (the picture between's own corners, the same draw)
            last_stream_ = nullptr;
            counts_.between_water++;
        } else {
            stream(first);
        }
        checked(draw_call(prim_indices_, count),
                "sceGxmDraw (primitives)");
        if (water_now_ && open_ < SCREENS && water_batches_.size() < 64) {
            water_batches_.push_back({first, count, prim_setup_});
        }
        static const uint64_t log_from = getenv("KF4_VITA_GS_LOG") ? strtoull(getenv("KF4_VITA_GS_LOG"), nullptr, 0) : 0;
        static int logged;
        if (log_from && counts_.scenes >= log_from && logged < 60) { // (KF4_VITA_GS_LOG=N: the batches from scene N on)
            float f[7];
            uint8_t c[4];
            const Setup &s = prim_setup_;
            logged++;
            fprintf(stderr, "[vita gs] scene %llu batch: %u vertices, prim 0x%x, variant 0x%x, blend 0x%x, z %s%s, alpha %.3f %.0f %.3f",
                    (unsigned long long)counts_.scenes, count, prim_bits_, s.variant, s.blend,
                    s.zfunc == SCE_GXM_DEPTH_FUNC_ALWAYS ? "always" : "gequal", s.zwrite ? " write" : "", s.alpha[0], s.alpha[1],
                    s.alpha[2]);
            if (s.texture) {
                fprintf(stderr, ", texture %.0fx%.0f", s.texture->w, s.texture->h);
            }
            for (uint32_t i = 0; i < count && i < 6; i += 2) {
                memcpy(f, first + i * PRIM_VERTEX, sizeof(f));
                memcpy(c, first + i * PRIM_VERTEX + 28, 4);
                fprintf(stderr, "; (%.3f %.3f %.3f %.3f) uv %.3f %.3f rgba %u %u %u %u", f[0], f[1], f[2], f[3], f[4], f[5], c[0],
                        c[1], c[2], c[3]);
            }
            fprintf(stderr, "\n");
        }
        counts_.prim_batches++;
    }

    // Memory for primitives, of the scene's. One block (PRIM_BYTES, 10,922 triangles) holds any frame of play, whose models
    // are native draws; the King's Map draws the world around as primitives, and what came after the block's end (the
    // rest of the map, its tint, its frame and its panel) was not drawn. A full block is followed by another, made the
    // first time it is wanted, out of the contiguous memory, and given back by the first scene that takes this memory again
    // after one that did not want it (begin_scene): a movie's pictures may need it
    void *take_mesh(uint32_t bytes, uint32_t align) {
        void *v = meshes_arena_.take(bytes, align);
        return v || !meshes_more_.base ? v : meshes_more_.take(bytes, align);
    }
    void give_mesh(const void *p, uint32_t bytes) {
        if (p) {
            (meshes_arena_.holds(p) ? meshes_arena_ : meshes_more_).give(p, bytes);
        }
    }

    // ---- What is not drawn any more let go (2026-12-24) ----
    // The models' and the textures' memory was only ever added to, and all of it let go when it was full: after some
    // eight maps, a frame of 150 to 240 ms in the middle of a walk, everything in view made again. Now each knows the
    // scene it was last drawn in, and when a store has little left what was not drawn for the longest goes until it has
    // room. Nothing drawn within LET_GO_AGE scenes does (ten seconds or so), so the chip and the frame kept for the
    // pictures between are long done with it. KF4_VITA_LET_GO=0: never, as before; =MB: with so much in use.
    static constexpr uint32_t LET_GO_AGE = 600;
    static uint32_t let_go_at() {
        static const uint32_t bytes = getenv("KF4_VITA_LET_GO") ? uint32_t(atof(getenv("KF4_VITA_LET_GO")) * 1048576.0) : 20u << 20;
        return bytes;
    }
    // How old what goes must be, for used - keep bytes of it to go: the bytes of each age, 128 scenes to a step
    struct Ages {
        uint32_t bytes[256] = {0};
        void add(uint32_t now, uint32_t used, uint32_t n) { bytes[used >= now ? 0 : std::min((now - used) / 128u, 255u)] += n; }
        uint32_t oldest(uint32_t wanted) const {
            uint32_t sum = 0, i = 256;
            while (i > 0 && sum < wanted) {
                sum += bytes[--i];
            }
            return std::max(i * 128u, LET_GO_AGE);
        }
    };

    // Between two scenes, at a vblank
    void let_go_some() {
        const uint32_t now = uint32_t(counts_.scenes);
        while (!later_.empty() && now - later_.front().scene > 120) { // (taken from a place that was wanted: make_skin_list)
            give_mesh(later_.front().at, later_.front().bytes);
            later_.pop_front();
        }
        const uint32_t full = let_go_at();
        if (going_step_ != 0) {
            const uint64_t from = now_us();
            models_going(full / 10 * 7);
            counts_.let_go_longest = std::max(counts_.let_go_longest, now_us() - from);
        } else if (full && meshes_arena_.used + meshes_more_.used > full && now - models_looked_ > LET_GO_AGE / 2) {
            models_looked_ = now;
            going_was_ = meshes_arena_.used + meshes_more_.used;
            going_step_ = 1;
            going_ages_ = Ages();
        } else if (full && textures_arena_.used > full && now - textures_looked_ > LET_GO_AGE / 2) {
            textures_looked_ = now;
            textures_let_go(now, full / 10 * 7);
        }
    }

    // The models' part of it, a little at each vblank (at once it was 10 to 12 ms): first the kept lists, 128 at a time;
    // the ages of all; how old what goes is; then the creatures' parts, the merged lists and the meshes. By the scenes' count
    // as the first step found it: a list kept then, whose meshes were made as young as itself, keeps them, and what is
    // asked for meanwhile is young
    enum : uint32_t { GOING_LISTS = 1, GOING_AGES = GOING_LISTS + 8, GOING_OLD = GOING_AGES + 16, GOING_MERGED, GOING_MESHES = GOING_MERGED + 8,
                      GOING_END = GOING_MESHES + 32 };
    // The part of a table's buckets that is one step's
    template <class Table> static std::pair<size_t, size_t> buckets_of(const Table &t, uint32_t step, uint32_t steps) {
        const size_t each = t.bucket_count() / steps + 1;
        return {std::min(step * each, t.bucket_count()), std::min((step + 1) * each, t.bucket_count())};
    }
    void models_going(uint32_t keep) {
        const uint32_t step = going_step_++, now = models_looked_;
        if (step < GOING_AGES) {
            for (uint32_t i = (step - GOING_LISTS) * (LISTS / 8); i < (step - GOING_LISTS + 1) * (LISTS / 8); i++) {
                DrawList &l = lists_[i];
                if (!l.valid) {
                    continue;
                }
                if (l.used < now && now - l.used > LET_GO_AGE) { // (it names its meshes, and holds them)
                    l = DrawList();
                    continue;
                }
                for (const ListMesh &m : l.gpu) {
                    if (m.g) {
                        m.g->used = std::max(m.g->used, l.used);
                    }
                }
                if (l.merged) {
                    const_cast<Merged *>(l.merged)->used = std::max(l.merged->used, l.used);
                }
            }
        } else if (step < GOING_OLD) {
            const auto part = buckets_of(meshes_, step - GOING_AGES, GOING_OLD - GOING_AGES);
            for (size_t b = part.first; b < part.second; b++) {
                for (auto m = meshes_.begin(b); m != meshes_.end(b); ++m) {
                    going_ages_.add(now, m->second.used, m->second.vertex_bytes + m->second.index_bytes);
                }
            }
        } else if (step == GOING_OLD) {
            for (const auto &m : merged_) {
                going_ages_.add(now, m.second.used, m.second.vertex_bytes + m.second.index_bytes);
            }
            for (const SkinList &l : skin_lists_) {
                if (l.valid) {
                    going_ages_.add(now, l.used, l.vertex_bytes + l.index_bytes);
                }
            }
            const uint32_t used = meshes_arena_.used + meshes_more_.used;
            going_age_ = going_ages_.oldest(used > keep ? used - keep : 0);
            if (now <= going_age_) {
                going_step_ = 0;
                return;
            }
            for (SkinList &l : skin_lists_) {
                if (l.valid && l.used < now - going_age_) {
                    give_mesh(l.vertices, l.vertex_bytes);
                    give_mesh(l.indices, l.index_bytes);
                    l = SkinList();
                    counts_.let_go[2]++;
                }
            }
        } else if (step < GOING_MESHES) {
            counts_.let_go[1] += old_ones_go(merged_, step - GOING_MERGED, GOING_MESHES - GOING_MERGED, now - going_age_);
        } else if (step < GOING_END) {
            if (const size_t gone = old_ones_go(meshes_, step - GOING_MESHES, GOING_END - GOING_MESHES, now - going_age_)) {
                counts_.let_go[0] += gone;
                meshes_recent_.forget();
            }
        } else {
            going_step_ = 0;
            let_go_line("models", going_was_, meshes_arena_.used + meshes_more_.used, going_age_);
        }
    }
    template <class Table> size_t old_ones_go(Table &table, uint32_t step, uint32_t steps, uint32_t before) {
        const auto part = buckets_of(table, step, steps);
        going_.clear();
        for (size_t b = part.first; b < part.second; b++) {
            for (auto m = table.begin(b); m != table.end(b); ++m) {
                if (m->second.used < before) {
                    going_.push_back(m->first);
                }
            }
        }
        for (const uint64_t key : going_) {
            const auto m = table.find(typename Table::key_type(key));
            give_mesh(m->second.vertices, m->second.vertex_bytes);
            give_mesh(m->second.indices, m->second.index_bytes);
            table.erase(m);
        }
        return going_.size();
    }

    void textures_let_go(uint32_t now, uint32_t keep) {
        const uint64_t from = now_us();
        const auto young = [&](const Bound &b) {
            if (b.from) {
                b.from->drawn = std::max(b.from->drawn, b.used);
            }
            if (b.palette) {
                b.palette->drawn = std::max(b.palette->drawn, b.used);
            }
        };
        for (const auto &b : bound_) {
            young(b.second);
        }
        Ages ages;
        for (const auto &t : texels_) {
            ages.add(now, t.second.drawn, t.second.bytes);
        }
        for (const auto &p : palettes_) {
            ages.add(now, p.second.drawn, 1024);
        }
        const uint32_t used = textures_arena_.used, age = ages.oldest(used > keep ? used - keep : 0);
        if (now <= age) {
            return;
        }
        const uint32_t before = now - age;
        const auto gone = [&](const Bound &b) {
            return (b.from && b.from->drawn < before) || (b.palette && b.palette->drawn < before);
        };
        for (auto b = bound_.begin(); b != bound_.end();) {
            b = gone(b->second) ? bound_.erase(b) : std::next(b);
        }
        for (auto b = by_content_.begin(); b != by_content_.end();) {
            b = gone(b->second) ? by_content_.erase(b) : std::next(b);
        }
        bound_recent_.forget();
        for (Kept &k : kept_) { // (one drawn since then has a texture drawn since then)
            if (k.valid && k.s.texture && k.used < before) {
                k.valid = false;
            }
        }
        state_changed();
        for (auto t = texels_.begin(); t != texels_.end();) {
            if (t->second.drawn < before) {
                if (t->second.data) {
                    textures_arena_.give(t->second.data, t->second.bytes);
                }
                t = texels_.erase(t);
                counts_.let_go[3]++;
            } else {
                ++t;
            }
        }
        for (auto p = palettes_.begin(); p != palettes_.end();) {
            if (p->second.drawn < before) {
                textures_arena_.give(p->second.at, 1024);
                p = palettes_.erase(p);
            } else {
                ++p;
            }
        }
        counts_.let_go_longest = std::max(counts_.let_go_longest, now_us() - from);
        let_go_line("textures", used, textures_arena_.used, age);
    }

    void let_go_line(const char *what, uint32_t was, uint32_t is, uint32_t age) {
        static const bool log = getenv("KF4_VITA_LET_GO_LOG") != nullptr;
        if (log) {
            fprintf(stderr, "[let go] vblank %llu: %s: %u KB used, now %u, those not drawn for %u scenes; gaps %u, %u, %u; the longest step so far %.2f ms\n",
                    (unsigned long long)vblanks_, what, was >> 10, is >> 10, age, unsigned(meshes_arena_.gaps()), unsigned(meshes_more_.gaps()),
                    unsigned(textures_arena_.gaps()), double(counts_.let_go_longest) / 1000.0);
        }
    }

    void *take_prims(uint32_t bytes, uint32_t align) {
        Arena &a = prims_[prim_arena_];
        if (void *v = a.take(bytes, align)) {
            return v;
        }
        std::vector<uint8_t *> &more = prims_more_[prim_arena_];
        size_t &at = prims_at_[prim_arena_];
        if (at == more.size()) {
            if (bytes + align > PRIM_BYTES || more.size() >= PRIM_MORE) {
                return nullptr;
            }
            uint8_t *block = static_cast<uint8_t *>(
                gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, PRIM_BYTES, SCE_GXM_MEMORY_ATTRIB_READ));
            if (!block) {
                return nullptr;
            }
            if (more.empty()) {
                prims_base_[prim_arena_] = a.base;
            }
            more.push_back(block);
            fprintf(stderr, "[vita gs] primitives' memory %d: %u KB more\n", prim_arena_, PRIM_BYTES >> 10);
        }
        a.base = more[at++];
        a.used = 0;
        return a.take(bytes, align);
    }

    // ---- The native draws -----------------------------------------------------------------------------
    // A map vertex's alpha as the GS gets it: VU1 holds it to 255 at most and the GIF takes the low byte of what is
    // left. Some floors have alphas below 0 (map 0's square, -300 to -1550): the PS2 shows them by that low byte, and
    // held to 0 the alpha test left the whole floor out
    static uint8_t mesh_alpha(int32_t a) { return uint8_t(std::min(a, 255) & 0xFF); }

    // A mesh in the chip's memory: 28 bytes a vertex (position and w, normal and wave, S and T, colour), its
    // triangles as 16-bit numbers, and its runs: the batches in a row that write the same registers, one draw each
    GpuMesh &mesh_of(const RdMeshData &m) {
        if (GpuMesh *recent = meshes_recent_.find(m.id)) {
            recent->used = uint32_t(counts_.scenes);
            return *recent;
        }
        auto it = meshes_.find(m.id);
        if (it != meshes_.end()) {
            it->second.used = uint32_t(counts_.scenes);
            meshes_recent_.put(m.id, &it->second);
            return it->second;
        }
        GpuMesh &g = meshes_[m.id];
        g.used = uint32_t(counts_.scenes);
        uint32_t n = uint32_t(m.vertices.size() / 16), triangles = 0;
        for (const RdBatch &b : m.batches) {
            triangles += uint32_t(b.triangles.size() / 3);
        }
        if (n == 0 || n > 64000 || triangles == 0) {
            counts_.meshes_refused += n > 64000;
            return g;
        }
        const int32_t *const words = m.vertices.all(mesh_words_);
        for (uint32_t i = 0; i < n && !m.vertices.narrow; i++) {
            const int32_t *v = words + size_t(i) * 16;
            for (int k = 0; k < 7; k++) {
                if (v[k] < -32768 || v[k] > 32767) {
                    counts_.meshes_refused++;
                    return g; // (a position or normal past 16 bits: not 0x000's packed vertices)
                }
            }
        }
        uint8_t *out = static_cast<uint8_t *>(take_mesh(n * MESH_VERTEX, 16));
        uint16_t *index = static_cast<uint16_t *>(take_mesh(triangles * 6, 4));
        if (!out || !index) {
            reset_wanted_ = true;
            meshes_.erase(m.id);
            meshes_recent_.forget();
            return no_mesh_; // (in no kept list: it was made in this call)
        }
        g.vertices = out;
        g.indices = index;
        g.vertex_bytes = n * MESH_VERTEX;
        g.index_bytes = triangles * 6;
        for (uint32_t i = 0; i < n; i++) {
            const int32_t *v = words + size_t(i) * 16;
            int16_t pos[4] = {int16_t(v[0]), int16_t(v[1]), int16_t(v[2]), int16_t(v[3])};
            int16_t nrm[4] = {int16_t(v[4]), int16_t(v[5]), int16_t(v[6]), int16_t(v[11] & 15)};
            float st[2] = {float(v[8]), float(v[9])};
            uint8_t col[4];
            for (int k = 0; k < 4; k++) {
                col[k] = k == 3 ? mesh_alpha(v[15]) : uint8_t(std::min(std::max(v[12 + k], 0), 255));
            }
            memcpy(out, pos, 8);
            memcpy(out + 8, nrm, 8);
            memcpy(out + 16, st, 8);
            memcpy(out + 24, col, 4);
            out += MESH_VERTEX;
        }
        // Each triangle's corners in one order, by their places. The maps have surfaces of two layers, the second the
        // same triangles with the corners the other way round; the chip's depth between the corners differs in its last
        // bits with their order, and the layers showed through each other in dots and stripes, tile by tile, that
        // moved with the view. (Nothing is culled by which way it faces, and flat shading is drawn smooth.)
        // (KF4_VITA_CORNERS=0: as the game has them)
        static const bool in_order = !getenv("KF4_VITA_CORNERS") || atoi(getenv("KF4_VITA_CORNERS")) != 0;
        uint32_t at = 0;
        for (size_t bi = 0; bi < m.batches.size(); bi++) {
            const RdBatch &b = m.batches[bi];
            bool joins = false;
            if (!g.runs.empty()) {
                const RdBatch &first = m.batches[g.runs.back().batch];
                joins = b.ad == first.ad && ((b.tag[0] >> 47) & 0x7FF) == ((first.tag[0] >> 47) & 0x7FF);
            }
            if (!joins) {
                g.runs.push_back({uint32_t(bi), at, 0});
            }
            Run &run = g.runs.back();
            for (uint32_t k = 0; k < b.count; k++) {
                const int32_t *v = words + size_t(b.first + k) * 16;
                run.add(0, float(v[0]), float(v[1]), float(v[2]));
                run.add_w(float(v[3]));
                const uint8_t a = mesh_alpha(v[15]);
                run.amin = std::min(run.amin, a);
                run.amax = std::max(run.amax, a);
            }
            for (size_t t = 0; t + 2 < b.triangles.size(); t += 3) {
                uint16_t *corner = index + at;
                for (int k = 0; k < 3; k++) {
                    corner[k] = uint16_t(b.first + b.triangles[t + k]);
                }
                if (in_order) {
                    std::sort(corner, corner + 3, [words](uint16_t x, uint16_t y) {
                        const int32_t *p = words + size_t(x) * 16, *q = words + size_t(y) * 16;
                        return std::lexicographical_compare(p, p + 3, q, q + 3);
                    });
                }
                at += 3;
            }
            run.index_count = at - run.first_index;
        }
        g.finish(m, op_pool_);
        g.ok = true;
        counts_.meshes++;
        counts_.mesh_bytes += n * MESH_VERTEX + triangles * 6;
        return g;
    }

    struct MeshUniforms {
        float m[4][4];  // the rows of the vertex matrix, to clip space
        float l[3][4], c[3][4], amb[4], tex[4];
        float pp[16], pc[16];
        float wave[64];
    };

    // (KF4_VITA_GS_TIMES=N: where a native draw's time goes, every N scenes; reading the clock costs most of a microsecond)
    uint64_t lap(uint64_t &since, int part) {
        if (times_every_) {
            uint64_t now = now_us();
            parts_us_[part] += now - since;
            since = now;
        }
        return since;
    }

    void draw_native(uint64_t value) {
        Stage stage(ST_FETCH);
        uint64_t at = times_every_ ? now_us() : 0;
        fetched_.clear();
        PORT_STAGE(ST_RECORD);
        static const bool slow = getenv("KF4_VITA_GS_SLOW") != nullptr; // (what a slow draw is said to be: only then)
        // The draw's record, camera and meshes where the game's thread left them, held until the draw is done
        // (rd_hold): read as they are needed, not copied
        RdHeld held;
        if (!rd_hold(value, held)) {
            counts_.lost++;
            return;
        }
        struct Release {
            RdHeld &held;
            ~Release() { rd_release(held); }
        } release{held};
        const RdDraw &d = *held.draw;
        if (d.program == RD_PROGRAM_PREPARE) {
            prepare_met(held, d);
            return;
        }
        const RdCamera &cam = *held.camera;
        counts_.mirror_draws += cam.mode == 1;
        if (cam.projection == 1 && d.kind != RD_KIND_PASS) { // (the reflection's own; a screen pass can have mode 1's too)
            mirror_new_ = true;
        } else if (mirror_new_ && cam.mode == 0) {
            mirror_cam_ = cam; // (the world's camera of the frame that drew the mirror image: draw_ripple)
            mirror_new_ = false;
            mirror_cam_ok_ = true;
            counts_.mirror_made++;
        }
        if (d.program != 0x700) {
            effects_flush();
        }
        struct Within { // (the registers an effect writes do not let out those that wait)
            bool &in;
            ~Within() { in = false; }
        } within{in_effect_};
        in_effect_ = d.program == 0x700;
        // (pictures between: how this frame's camera moved from the frame before's)
        const TapeCamera *tc = between_on_ ? &tape_camera(value, d.camera, cam) : nullptr;
        // (the meshes' kept list, for the programs drawn below: without their memory read. The others' draws, and
        // all with KF4_VITA_GS_KEEP=0 or KF4_VITA_GS_SLOW, have their meshes fetched)
        DrawList *list = nullptr;
        if (keep_ && !slow && (d.program == 0 || d.program == 0x700 || d.program == 0x5A0)) {
            list = &list_of(held, d.program == 0x5A0);
        } else if (d.program != 0x280 || slow) { // (a skinned model's are read where they are)
            fetch_held(held);
        }
        PORT_STAGE(ST_FETCH);
        slow_program_ = d.program;
        slow_meshes_ = fetched_.size();
        for (size_t i = 0; slow && i < fetched_.size(); i++) {
            const auto &mesh = fetched_[i];
            slow_mesh_ = slow_mesh_ ? slow_mesh_ : mesh->id;
            slow_batches_ += mesh->batches.size();
            for (const RdBatch &b : mesh->batches) {
                slow_ad_ += b.ad.size() / 2;
            }
        }
        if (d.program == 0x280) {
            draw_skinned(held, d, cam, at, tc);
            return;
        }
        if (d.program == RD_PROGRAM_PASS) {
            draw_pass(d);
            fetched_.clear();
            return;
        }
        if (d.program == RD_PROGRAM_RIPPLE || d.program == RD_PROGRAM_GS_STRIP) {
            if (d.program == RD_PROGRAM_RIPPLE) {
                draw_ripple(d, cam, tc);
            } else {
                draw_gs_strip();
            }
            fetched_.clear();
            return;
        }
        // (program 0x700, the effects: 0x000's maths with the model's colour for the vertices' and no point lights,
        // its flipbook's TEX0 put in; 0x5A0, the shadows: 0x000's maths from the silhouette meshes, whose colours are
        // 0, with no lights)
        const bool effect = d.program == 0x700, shadow = d.program == 0x5A0;
        // (KF4_VITA_GS_LEAVE=bits: 1 the effects, 2 the shadows left out, to time the rest)
        static const int leave = getenv("KF4_VITA_GS_LEAVE") ? atoi(getenv("KF4_VITA_GS_LEAVE")) : 0;
        if ((effect && (leave & 1)) || (shadow && (leave & 2))) {
            fetched_.clear();
            return;
        }
        if (d.program != 0 && !effect && !shadow) {
            counts_.programs_left[d.program]++;
            fetched_.clear();
            return;
        }
        counts_.draws++;
        counts_.effects += effect;
        counts_.shadows += shadow;
        // VU1's set-up in plain floats (vu1_record.cpp's record_000_maths): the vertex matrix, the light directions
        // in the part's space, the point lights in the part's space
        float vm[16];
        const float *ws = &cam.world_screen[0][0], *model = &d.model[0][0], *dir = &d.light_dir[0][0];
        moved(ws, model, vm);
        int points = effect || shadow ? 0 : std::max(0, std::min(4, int(int16_t(d.point_count))));
        bool wave = d.program == 0 && (d.flags & RD_DRAW_WAVE_UVS) != 0;
        const bool unseen = reflection_unseen();
        MeshUniforms u;
        bool lights_made = false;
        // (the lights' part of the set-up, made when the draw's first run in view needs it: most draws have none)
        auto make_lights = [&]() {
            float ld[16];
            moved(dir, model, ld);
            memset(&u, 0, sizeof(u));
            for (int i = 0; i < 3 && !shadow; i++) {
                u.l[i][0] = ld[i];
                u.l[i][1] = ld[4 + i];
                u.l[i][2] = ld[8 + i];
                memcpy(u.c[i], d.light_col[i], 12);
            }
            if (!shadow) {
                memcpy(u.amb, d.light_col[3], 12);
            }
            for (int l = 0; l < points; l++) {
                float p[3] = {d.point_pos[l][0] - model[12], d.point_pos[l][1] - model[13], d.point_pos[l][2] - model[14]};
                u.pp[l * 4 + 0] = model[0] * p[0] - model[4] * p[1] - model[8] * p[2];
                u.pp[l * 4 + 1] = -model[1] * p[0] + model[5] * p[1] - model[9] * p[2];
                u.pp[l * 4 + 2] = -model[2] * p[0] - model[6] * p[1] + model[10] * p[2];
                u.pp[l * 4 + 3] = d.point_pos[l][3];
                memcpy(&u.pc[l * 4], d.point_col[l], 12);
            }
            if (wave) {
                const uint32_t *offsets = reinterpret_cast<const uint32_t *>(&d.parent[0][0]);
                for (int i = 0; i < 16; i++) {
                    u.wave[i * 4] = float(offsets[i] & 0xFFFF);
                    u.wave[i * 4 + 1] = float(offsets[i] >> 16);
                }
            }
            lights_made = true;
        };
        ViewPlanes planes, planes_before;
        // Out of this camera's view. With pictures between, of the frame before's camera's too: what only that one
        // sees is drawn (outside the picture), since the picture between the two frames sees some of it.
        const bool widen = tc && tc->moves && !cams_cut_ && tape_live_;
        float vm_arm[2][16];
        const bool arm = tc && d.kind == RD_KIND_ARM && arm_between(d, cam, 1, vm_arm) && tape_live_;
        float vm_before[16];
        bool before_made = false;
        auto outside = [&](const float *box, float w) {
            view_planes(vm, front_.registers(), planes);
            if (!planes.outside(box, w)) {
                return false;
            }
            if (!widen) {
                return true;
            }
            if (!before_made) {
                moved(tc->before, vm, vm_before);
                before_made = true;
            }
            view_planes(vm_before, front_.registers(), planes_before);
            if (planes_before.outside(box, w)) {
                return true;
            }
            counts_.between_widened++;
            return false;
        };
        float cut[2][4];
        const bool mirror = mirror_cut(cam, vm, nullptr, cut);
        const VertexProgram &program = mesh_programs_[(mirror ? 5 : 0) + (effect ? 4 : (points ? 1 : 0) | (wave ? 2 : 0))];
        // the fog: F = fog.z + fog.w / w, of 255
        fog_ab_[0] = d.fog[2] / 255.0f;
        fog_ab_[1] = d.fog[3] / 255.0f;
        float placed[3] = {-1.0f, 0.0f, 0.0f}; // (the Z range and XYOFFSET the matrix was made for)
        float tex_scale[2] = {0.0f, 0.0f};
        bool uniforms_set = false;
        Setup made, solid;
        lap(at, 0);
        if (!list) {
            make_list(scratch_list_, shadow);
            scratch_list_.whole = false;
            list = &scratch_list_;
            fetched_.clear();
        }
        PORT_STAGE(ST_CULL);
        if (list->whole && cull_ && !effect) {
            if (shadow && (list->told == 0 || uint32_t(counts_.scenes) - list->told > 600)) { // (as a skinned list's)
                tell_box(*list);
            }
            // (every mesh of the draw out of view at once: the box around them all outside a plane. A shadow: or its
            // model hidden behind walls, occl_ above)
            bool out = unseen;
            if (!out && shadow && occl_can() && occl_owner_hidden(d)) {
                out = true;
                counts_.occl_shadows++;
            }
            if (!out) {
                out = outside(list->box, list->w);
            }
            if (out) {
                Stage leaving(ST_LEAVE);
                if (put_ops(list->net, d.fogcol)) {
                    state_changed();
                }
                counts_.ad_writes += list->net_count;
                counts_.meshes_culled += list->culled;
                counts_.meshes_refused += list->refused;
                counts_.reflection_skipped += unseen ? list->culled : 0;
                counts_.mirror_out += cam.mode == 1;
                counts_.lists_culled++;
                vertex_uniforms_ = false;
                return;
            }
        }
        // A run's set-up made the chip's: its programs, pixel state, texture and the draw's uniforms. False: not drawn
        auto set_up = [&](const Run &run, uint32_t prim) {
            PORT_STAGE(ST_SETUP);
            const Setup &s0 = keep_ ? setup_of(run.kept, prim, made) : (make_setup(front_.registers(), prim, true, 0, 0, made), made);
            const Setup &s = solid_ && run.amin >= 128 && !effect && !shadow ? solid_of(s0, run, solid) : s0;
            if (!effect && !shadow && s0.draw && &s == &s0 && (s0.blend >> 4 & 0xF) != 0) {
                // (why a blended run of a map's mesh stays blended, for --stats)
                constexpr uint32_t over = SCE_GXM_BLEND_FUNC_ADD << 4 | SCE_GXM_BLEND_FACTOR_SRC_ALPHA << 8 |
                                          SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA << 12;
                const int why = (s0.blend & ~0xFu) != over ? 0 : (s0.variant & F_AFIX) ? 1 :
                                (s0.variant & F_TME) && (s0.variant & F_TCC) ? 2 : run.amin < 128 ? 3 : 4;
                counts_.blended_runs[why]++;
                counts_.blended_tris[why] += run.index_count / 3;
            }
            lap(at, 3);
            PORT_STAGE(ST_APPLY);
            if (!s.draw || !apply(s, program, 1)) {
                lap(at, 4);
                return false;
            }
            lap(at, 4);
            PORT_STAGE(ST_UNIFORMS);
            float sx = s.texture ? s.texture->sx / 4096.0f : 0.0f, sy = s.texture ? s.texture->sy / 4096.0f : 0.0f;
            if (!uniforms_set || !vertex_uniforms_ || placed[0] != s.zmax || placed[1] != s.ofx || placed[2] != s.ofy ||
                tex_scale[0] != sx || tex_scale[1] != sy) {
                // the vertex matrix on to clip space: X and Y from the GS's pixels (a pixel's middle a half on) to
                // -1..1 over the frame, Y up; Z from 0..zmax to -1..1 (so the chip cuts at the GS's far and near
                // planes), or at the far plane (the modern sky); w as it is
                if (!lights_made) {
                    make_lights();
                }
                const float ax = -(s.ofx - 0.5f) * (2.0f / s.gw) - 1.0f, ay = -(s.ofy - 0.5f) * (2.0f / s.gh) - 1.0f;
                for (int col = 0; col < 4; col++) {
                    float x = vm[col * 4], y = vm[col * 4 + 1], z = vm[col * 4 + 2], w = vm[col * 4 + 3];
                    u.m[0][col] = x * (2.0f / s.gw) + w * ax;
                    u.m[1][col] = -(y * (2.0f / s.gh) + w * ay);
                    u.m[2][col] = d.program == 0 && (d.flags & RD_DRAW_FAR_Z) ? -w : z * (2.0f / s.zmax) - w;
                    u.m[3][col] = w;
                }
                u.tex[0] = sx;
                u.tex[1] = sy;
                void *buffer = nullptr;
                checked(sceGxmReserveVertexDefaultUniformBuffer(context_, &buffer), "sceGxmReserveVertexDefaultUniformBuffer");
                tape_1(T_RESERVE_V);
                for (int i = 0; i < 4; i++) {
                    set(buffer, program.m[i], 4, u.m[i]);
                }
                for (int i = 0; i < 3; i++) {
                    set(buffer, program.l[i], 4, u.l[i]);
                    set(buffer, program.c[i], 4, u.c[i]);
                }
                set(buffer, program.amb, 4, u.amb);
                set(buffer, program.tex, 4, u.tex);
                set(buffer, program.fogab, 4, fog_ab_);
                set(buffer, program.pp, 16, u.pp);
                set(buffer, program.pc, 16, u.pc);
                set(buffer, program.wave, 64, u.wave);
                set(buffer, program.col, 4, d.colour[0]);
                set(buffer, program.cut, 4, cut[0]);
                if (arm) {
                    tape_move(program, d.camera, s, vm_arm[0], nullptr, false, false, true);
                } else if (widen) {
                    tape_move(program, d.camera, s, vm, nullptr, d.program == 0 && (d.flags & RD_DRAW_FAR_Z), mirror);
                }
                placed[0] = s.zmax;
                placed[1] = s.ofx;
                placed[2] = s.ofy;
                tex_scale[0] = sx;
                tex_scale[1] = sy;
                uniforms_set = vertex_uniforms_ = true;
                counts_.vertex_uniforms++;
            }
            lap(at, 5);
            return true;
        };
        if (list->merged && !effect) {
            const Merged &merged = *list->merged;
            for (const Stretch &stretch : merged.stretches) {
                const Run &run = stretch.run;
                PORT_STAGE(ST_REGS);
                bool changed = run.fogcol && front_.put(gs_reg::fogcol, d.fogcol);
                changed |= put_ops(run.ops);
                if (changed) {
                    state_changed();
                }
                counts_.ad_writes += run.ad_count;
                counts_.runs_seen += stretch.blocks;
                if (unseen && cull_ && run.cullable) {
                    counts_.reflection_skipped += stretch.blocks;
                    continue;
                }
                const uint32_t prim = front_.prim_in_effect();
                int ready = -1; // (its set-up: not asked for yet, 0 not drawn, 1 made)
                uint32_t first = 0, end = 0, skipped = 0;
                auto draw = [&]() {
                    if (end == first) {
                        return;
                    }
                    if (ready < 0) {
                        ready = set_up(run, prim);
                    }
                    if (ready) {
                        PORT_STAGE(ST_DRAW);
                        stream(merged.vertices);
                        checked(draw_call(merged.indices + first, end - first), "sceGxmDraw (merged meshes)");
                        counts_.runs++;
                        counts_.merged_runs++;
                        counts_.triangles += (end - first) / 3;
                        counts_.flat += !bits(prim, 3, 1);
                    }
                    first = end = 0;
                };
                for (uint32_t k = 0; k < stretch.pieces; k++) {
                    const Piece &piece = merged.pieces[stretch.first_piece + k];
                    PORT_STAGE(ST_CULL);
                    if (cull_ && run.cullable && outside(piece.box, run.w)) {
                        skipped++;
                        continue;
                    }
                    // (one piece out of view between two in it is drawn with them: the chip leaves it out for less than
                    // another draw call takes)
                    if (end != first && skipped > 1) {
                        draw();
                        PORT_STAGE(ST_CULL);
                    }
                    skipped = 0;
                    if (end == first) {
                        first = piece.first_index;
                    }
                    end = piece.first_index + piece.index_count;
                }
                draw();
                counts_.merged_blocks += stretch.blocks;
            }
            vertex_uniforms_ = false;
            return;
        }
        for (size_t at_mesh = 0; at_mesh < list->gpu.size(); at_mesh++) {
            const ListMesh &e = list->gpu[at_mesh];
            if (!e.g) {
                counts_.meshes_refused++;
                continue;
            }
            lap(at, 1);
            if (!e.ok) {
                continue;
            }
            PORT_STAGE(ST_CULL);
            if (cull_ && e.cullable && !effect) { // (an effect's registers are not the mesh's own: its flipbook)
                if (unseen) {
                    leave_out(e.fogcol, e.net, e.net_count, d);
                    counts_.reflection_skipped++;
                    continue;
                }
                if (outside(e.box, e.w)) {
                    leave_out(e.fogcol, e.net, e.net_count, d);
                    lap(at, 3);
                    continue;
                }
            }
            GpuMesh &g = *e.g;
            const RdMeshData *mesh = list->meshes[at_mesh].get(); // (read only for an effect's batches)
            for (const Run &run : g.runs) {
                PORT_STAGE(ST_REGS);
                // what the VU1 run kicks before its strip, as the GS gets it (pcr_native.cpp's draw): the draw's
                // FOGCOL, its batch's A+D writes, its PRIM
                if (keep_ && !effect) {
                    bool changed = run.fogcol && front_.put(gs_reg::fogcol, d.fogcol);
                    changed |= put_ops(run.ops);
                    if (changed) {
                        state_changed();
                    }
                    lap(at, 7);
                } else {
                    const RdBatch &b = mesh->batches[run.batch];
                    if (run.fogcol) {
                        front_.write(gs_reg::fogcol, d.fogcol);
                    }
                    if (effect) {
                        // (vu1_ad_700's, written as they are made: the flipbook's TEX0 in the second one's place)
                        uint32_t named, put[4];
                        memcpy(&named, &d.colour[1][3], 4);
                        memcpy(put, d.colour[2], 16);
                        const bool flip = b.ad.size() >= 4 && uint16_t(b.ad[3] & 0x3FFF) == uint16_t(named);
                        for (size_t i = 0; i + 1 < b.ad.size(); i += 2) {
                            if (flip && i == 2) {
                                front_.write(put[2] & 0xFF, uint64_t(put[0]) | uint64_t(put[1]) << 32);
                            } else {
                                front_.write(uint32_t(b.ad[i]), b.ad[i + 1]);
                            }
                        }
                    } else {
                        for (size_t i = 0; i + 1 < b.ad.size(); i += 2) {
                            front_.write(uint32_t(b.ad[i]), b.ad[i + 1]);
                        }
                    }
                    lap(at, 7);
                    front_.write(gs_reg::prim, run.prim);
                }
                counts_.ad_writes += run.ad_count;
                lap(at, 2);
                counts_.runs_seen++;
                if (run.index_count == 0) {
                    counts_.runs_empty++;
                    continue;
                }
                uint32_t prim = front_.prim_in_effect();
                if (effect) {
                    if (effects_together_ && keep_ && !mirror) {
                        const size_t end = &run == &g.runs.back() ? mesh->batches.size() : (&run + 1)->batch;
                        if (effect_waits(*mesh, run, end, d, setup_of(run.kept, prim, made), ws, widen)) {
                            counts_.triangles += run.index_count / 3;
                            continue;
                        }
                    }
                    effects_flush();
                }
                PORT_STAGE(ST_CULL);
                // (out of view: its registers are written as if it were drawn, the rest is saved)
                if (cull_ && run.cullable && g.runs.size() > 1) { // (a mesh of one run: the mesh's test was this one)
                    if (outside(run.box[0], run.w)) {
                        counts_.runs_culled++;
                        lap(at, 3);
                        continue;
                    }
                }
                if (!set_up(run, prim)) {
                    continue;
                }
                PORT_STAGE(ST_DRAW);
                stream(g.vertices);
                checked(draw_call(g.indices + run.first_index, run.index_count),
                        "sceGxmDraw (a mesh)");
                counts_.runs++;
                counts_.triangles += run.index_count / 3;
                counts_.flat += !bits(prim, 3, 1);
                lap(at, 6);
            }
            PORT_STAGE(ST_FETCH);
        }
        // (the next draw's uniforms are its own, whatever the scene's state)
        vertex_uniforms_ = false;
        fetched_.clear();
    }

    // ---- The screen passes ----------------------------------------------------------------------------------
    // A screen pass (RD_PROGRAM_PASS: the brightness, a tint, a fill, the fade ...): the packets the PS2 path's would
    // have been (pass_draw.hpp), given to the packet reader, so the registers are left as the game leaves them and
    // the sprites come back as primitives. The brightness and the tint are the frame times a colour, which the game
    // draws as sprites that read the frame they are drawn into; here they are flat sprites blended as a product
    // (add_primitive), and nothing at all when the colour is 128: the frame as it is.
    void draw_pass(const RdDraw &d) {
        Stage stage(ST_READER);
        RdPass p;
        rd_pass_of(d, p);
        counts_.passes++;
        pass_stream_.q.clear();
        pass_stream(p, PassMove(), pass_stream_);
        state_changed();
        pass_ = p.pass;
        pass_skip_ = p.pass == RD_PASS_SCALE && p.arg[0] == 0x80 && p.arg[1] == 0x80 && p.arg[2] == 0x80;
        const std::vector<uint64_t> &q = pass_stream_.q;
        size_t n = q.size() / 2;
        for (size_t i = 0; i < n;) {
            uint64_t tag = q[i * 2], regs = q[i * 2 + 1];
            i++;
            uint32_t nloop = uint32_t(tag & 0x7FFF), nreg = uint32_t(tag >> 60);
            nreg = nreg ? nreg : 16;
            if ((tag >> 46) & 1) {
                front_.write_packed_tag((tag >> 47) & 0x7FF);
            } else {
                front_.write_packed_tag_no_pre();
            }
            for (uint32_t k = 0; k < nloop * nreg && i < n; k++, i++) {
                front_.write_packed_qword(uint32_t(regs >> ((k % nreg) * 4)) & 0xF, q[i * 2], q[i * 2 + 1]);
            }
        }
        state_changed();
        pass_ = 0;
        pass_skip_ = false;
    }

    // The window a camera of the world (mode 0) or of the mirror image (1) draws the creatures into, for the game's
    // thread: it leaves out a creature of that camera's wholly out of it before sending it (rd_view_window_get,
    // NativeDraw_SkinnedOutOfView). Only the creatures' draws say it: other models of mode 0 go elsewhere (the menus')
    struct Published {
        uint64_t serial = ~uint64_t(0);
        uint32_t camera = ~0u;
    } published_[2];
    void publish_window(const RdDraw &d, const RdCamera &cam) {
        if (d.kind != RD_KIND_ENTITY || cam.mode > 1 || (published_[cam.mode].serial == scene_serial_ && published_[cam.mode].camera == d.camera)) {
            return;
        }
        published_[cam.mode] = {scene_serial_, d.camera};
        float window[4];
        window_of(front_.registers(), window);
        rd_view_window_put(cam.mode, window);
    }

    // The mirror image (the reflection of maps 008, 009 and 014, map 041's mirror) cut at its water, as the PC
    // renderers cut it (vu1_record.hpp's vu1_mirror_plane, port_reflection_clip()): the game mirrors the whole scene and
    // cuts nothing, so what is under the water shows over it. cut: for each vertex matrix, the row whose product with
    // a vertex's place is its distance from the water, more than 0 on the eye's side. False: nothing to cut.
    bool mirror_cut(const RdCamera &cam, const float *vm0, const float *vm1, float cut[2][4]) {
        if (cam.mode != 1 || !cut_ok_) {
            return false;
        }
        if (!cut_known_ || memcmp(&cam, &cut_camera_, sizeof(cam)) != 0) {
            cut_camera_ = cam;
            cut_known_ = true;
            cut_on_ = port_reflection_clip() && vu1_mirror_plane(cam, cut_plane_);
        }
        if (!cut_on_) {
            return false;
        }
        const float *vms[2] = {vm0, vm1 ? vm1 : vm0};
        for (int k = 0; k < 2; k++) {
            for (int col = 0; col < 4; col++) {
                const float *v = &vms[k][col * 4];
                cut[k][col] = cut_plane_[0] * v[0] + cut_plane_[1] * v[1] + cut_plane_[2] * v[2] + cut_plane_[3] * v[3];
            }
        }
        counts_.mirror_cuts++;
        return true;
    }

    // The world drawn again for the water's reflection (FRAME_1 the 256 x 256 buffer at 0x2BC0, game_loop.c's case
    // 2), while no frame of the last few had any of the water on the screen (draw_ripple's boxes; the chip's own
    // word, below): the game draws it whenever the map has the water, a second world each frame. Left out then; the
    // water's first frames in view have the reflection's buffer as the game cleared it.
    bool reflection_unseen() {
        uint64_t frame = front_.registers().reg[gs_reg::frame_1];
        if (bits(frame, 0, 9) != 350 || bits(frame, 16, 6) != 4) {
            return false;
        }
        return water_unseen();
    }

    // (the same, whatever is drawn into now: the game asks too, and leaves the mirrored world out at its source,
    // port_reflection_unseen)
    bool water_unseen() {
        if (!skip_reflection_) {
            return false;
        }
        if (counts_.shown > water_seen_ + 3) {
            return true;
        }
        // (the chip's word on the frames just drawn: the water was in the frame and every pixel of it behind something.
        // Not while blocks of it reach past the GS's range: the chip saw only the triangles drawn)
        if (counts_.shown <= water_near_ + 3) {
            return false;
        }
        if (vis_polled_ != counts_.shown) {
            vis_polled_ = counts_.shown;
            vis_poll();
        }
        return vis_tested_ != 0 && counts_.shown <= vis_tested_ + 4 && vis_tested_ > vis_passed_ + 2;
    }

    // ---- Is the reflection's water behind something? ----------------------------------------------------
    // The chip can say whether a draw had a pixel that passed the depth test (GXM's visibility test: a count for each
    // of its cores in a buffer of ours, there once the scene is drawn). At the end of a screen's scene the water's
    // strips are drawn twice more, writing nothing: once against the scene's depth (did any of it show?), once with
    // no depth test (was any of it in the frame at all?). The bars beside the frame, always drawn, are counted too:
    // the proof that the chip counts, without which the answer is not used (an emulator may count nothing). The
    // answer is read a frame or two later, when that scene is done; until the water shows again the mirrored world
    // is left out, and the water's first frames in view have no reflection.
    // (a count for each of the chip's cores, a stride apart: 1024 counts each. 1 to 3 are the water's, OCCL_FIRST on the
    // creatures' and objects')
    static constexpr uint32_t VIS_BYTES = 65536, VIS_STRIDE = 4096, OCCL_FIRST = 8, OCCL_MAX = VIS_STRIDE / 4 - OCCL_FIRST;
    struct Vis {
        bool asked = false, pending = false, water = false; // (water: the water was asked after)
        int arena = 0;
        uint32_t want = 0;
        uint64_t frame = 0;
    };
    struct WaterBatch {
        const uint8_t *first;
        uint32_t count;
        Setup setup;
    };

    uint32_t *vis_buffer(int slot) { return vis_base_ + size_t(slot) * (VIS_BYTES / 4); }

    void vis_begin(int slot) {
        water_batches_.clear();
        vis_scene_ = false;
        if (slot < SCREENS && !vis_[slot].pending) {
            occl_asked_[slot].clear();
        }
        if (!vis_base_ || !vis_on_) {
            return;
        }
        int buffer = SCREENS; // (the scenes that ask nothing: a buffer nothing reads)
        if (slot < SCREENS && skip_reflection_) {
            vis_poll();
            if (!vis_[slot].pending) {
                memset(vis_buffer(slot), 0, VIS_BYTES);
                buffer = slot;
                vis_scene_ = true;
            }
        }
        if (vis_set_ != buffer) {
            int err = sceGxmSetVisibilityBuffer(context_, vis_buffer(buffer), VIS_STRIDE);
            if (err < 0) {
                fprintf(stderr, "[vita gs] sceGxmSetVisibilityBuffer: 0x%08x; the reflection's water is not asked after\n", unsigned(err));
                vis_on_ = false;
                vis_scene_ = false;
                return;
            }
            vis_set_ = buffer;
        }
    }

    // The two draws that ask, for the scene that is open
    void vis_draw() {
        if (!vis_scene_ || water_batches_.empty()) {
            water_batches_.clear();
            return;
        }
        // (the test on around each draw only, in this scene: an apply can end it, and a scene with no buffer of counts
        // must never draw with it on)
        const int slot = open_;
        const uint64_t scene = scene_serial_;
        // (the first against the scene's depth, of a copy of the strips at the water's own surface: they are drawn 16
        // below it (draw_ripples), and the map draws its surface after them in the same plane, so against that
        // surface's depth no strip ever showed)
        for (int pass = 0; pass < 2; pass++) {
            for (const WaterBatch &b : water_batches_) {
                Setup s = b.setup;
                s.variant = 0;
                s.texture = nullptr;
                s.stencil = 0;
                s.zwrite = false;
                if (pass) {
                    s.zfunc = SCE_GXM_DEPTH_FUNC_ALWAYS;
                }
                s.blend = blend_of(SCE_GXM_BLEND_FUNC_NONE, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_COLOR_MASK_NONE);
                if (!apply(s, prim_program_, 0) || open_ != slot || scene_serial_ != scene || !vis_scene_) {
                    continue;
                }
                const uint8_t *first = b.first;
                if (!pass) {
                    uint8_t *raised = static_cast<uint8_t *>(take_prims(b.count * PRIM_VERTEX, 4));
                    if (raised) {
                        memcpy(raised, b.first, size_t(b.count) * PRIM_VERTEX);
                        const float up = 2.0f * 64.0f / b.setup.zmax; // (48 above the surface: past the rounding of the two)
                        for (uint32_t k = 0; k < b.count; k++) {
                            float *f = reinterpret_cast<float *>(raised + size_t(k) * PRIM_VERTEX);
                            f[2] += up * f[3];
                        }
                        first = raised;
                    }
                }
                stream(first);
                occl_test(pass ? 2 : 1);
                checked(draw_call(prim_indices_, b.count),
                        "sceGxmDraw (is the water seen?)");
                occl_test_end(pass ? 2 : 1);
                vis_[open_].asked = true;
                vis_[open_].water = true;
                vis_[open_].frame = counts_.shown;
            }
        }
        water_batches_.clear();
    }

    // ---- Hidden behind walls (2026-12-21; docs/port/VITA.md, "Creatures behind walls") ----
    // Before a creature's or a map object's skinned draw (a cell's gate is one) in a screen's scene, a box around it is
    // drawn, writing nothing, under the chip's visibility test with a count of its own: whether any of the box's pixels
    // passed the depth test. A draw whose box was hidden twice running is left out while that holds, and its shadow with
    // it. (The models' own draws were counted at first: at the Heart of the Forest the chip crashed counting them, the
    // Vita needing a restart, and not while counting the boxes, drawn as the water's are, untextured with no alpha test.) The answer comes a frame or two late, so what comes out from
    // behind a wall is drawn a frame late. Not after the camera jumped, and an answer older than OCCL_STALE frames is
    // not used.
    static constexpr uint64_t OCCL_STALE = 4;
    struct OcclState {
        uint64_t tested = 0;
        uint8_t hidden = 0; // answers running that saw nothing
    };
    std::unordered_map<uint64_t, OcclState> occl_;
    std::unordered_map<uint64_t, uint64_t> occl_owner_tested_, occl_owner_seen_; // (by the model: its shadow's)
    std::unordered_map<uint64_t, uint32_t> occl_count_; // a key's draws so far this frame
    uint64_t occl_count_frame_ = ~uint64_t(0);
    struct OcclAsked {
        uint64_t key, owner;
        bool spoiled; // (some of its draws were in another scene: its answer not used)
    };
    std::vector<OcclAsked> occl_asked_[SCREENS]; // each count's from OCCL_FIRST
    // One draw's question: asked at its first draw in a screen's scene that asks (occl_ask), the test on around each of
    // its draws in that scene only (a scene can end within a draw: an apply for another buffer, a picture between)
    struct OcclDraw {
        bool want = false;
        uint64_t key = 0, owner = 0;
        int index = -1, slot = -1;
        uint64_t scene = 0;
    };
    const bool occl_on_ = !getenv("KF4_VITA_OCCLUSION") || atoi(getenv("KF4_VITA_OCCLUSION")) != 0;

    static uint64_t occl_mix(uint64_t h, uint64_t v) {
        h = (h ^ v) * 0x9E3779B97F4A7C15ull;
        return h ^ (h >> 29);
    }
    static uint64_t occl_owner(const RdDraw &d) { return occl_mix(occl_mix(0x51, d.id[0]), d.camera); }
    // (the draw's identity and which of the frame's draws of it this is)
    uint64_t occl_key(const RdDraw &d) {
        if (occl_count_frame_ != counts_.shown) {
            occl_count_frame_ = counts_.shown;
            occl_count_.clear();
        }
        uint64_t k = occl_mix(occl_mix(occl_mix(occl_mix(occl_mix(1, d.kind), d.id[0]), d.id[1]), d.id[2]), d.camera);
        return occl_mix(k, occl_count_[k]++);
    }
    bool occl_can() const { return occl_on_ && open_ >= 0 && open_ < SCREENS && !cams_cut_ && prev_cams_ok_; }
    bool occl_hidden(uint64_t key) const {
        auto it = occl_.find(key);
        return it != occl_.end() && it->second.hidden >= 2 && counts_.shown - it->second.tested <= OCCL_STALE;
    }
    bool occl_owner_hidden(const RdDraw &d) const {
        const uint64_t owner = occl_owner(d);
        auto t = occl_owner_tested_.find(owner);
        if (t == occl_owner_tested_.end() || counts_.shown - t->second > OCCL_STALE) {
            return false;
        }
        auto seen = occl_owner_seen_.find(owner);
        return seen == occl_owner_seen_.end() || seen->second + 1 < t->second;
    }
    // A count for the draw to come: its number, or -1 (none left, or this scene asks nothing)
    int occl_ask(uint64_t key, uint64_t owner) {
        if (open_ < 0 || open_ >= SCREENS || !vis_scene_ || occl_asked_[open_].size() >= OCCL_MAX) {
            return -1;
        }
        occl_asked_[open_].push_back({key, owner, false});
        vis_[open_].asked = true;
        vis_[open_].frame = counts_.shown;
        counts_.occl_asked++;
        return int(OCCL_FIRST + occl_asked_[open_].size() - 1);
    }
    // The test on for one of o's draws, in the scene it asked in (asking at its first): false, not on
    bool occl_before(OcclDraw &o) {
        if (!o.want) {
            return false;
        }
        if (o.slot == -1) {
            o.index = occl_ask(o.key, o.owner);
            o.slot = o.index >= 0 ? open_ : -2;
            o.scene = scene_serial_;
        }
        if (o.index < 0) {
            return false;
        }
        if (open_ != o.slot || scene_serial_ != o.scene || !vis_scene_) {
            auto &asked = occl_asked_[o.slot];
            if (size_t(o.index - OCCL_FIRST) < asked.size() && asked[o.index - OCCL_FIRST].key == o.key) {
                counts_.occl_spoiled += !asked[o.index - OCCL_FIRST].spoiled;
                asked[o.index - OCCL_FIRST].spoiled = true;
            }
            return false;
        }
        occl_test(o.index);
        return true;
    }
    void occl_test(int index) {
        if (index < 0) {
            return;
        }
        sceGxmSetFrontVisibilityTestEnable(context_, SCE_GXM_VISIBILITY_TEST_ENABLED);
        sceGxmSetFrontVisibilityTestOp(context_, SCE_GXM_VISIBILITY_TEST_OP_INCREMENT);
        sceGxmSetFrontVisibilityTestIndex(context_, uint32_t(index));
    }
    void occl_test_end(int index) {
        if (index >= 0) {
            sceGxmSetFrontVisibilityTestEnable(context_, SCE_GXM_VISIBILITY_TEST_DISABLED);
        }
    }
    void occl_answer(int slot, uint64_t frame, const uint32_t *words) {
        const auto &asked = occl_asked_[slot];
        for (size_t i = 0; i < asked.size(); i++) {
            uint32_t pixels = asked[i].spoiled;
            for (uint32_t at = 0; at < VIS_BYTES / 4; at += VIS_STRIDE / 4) {
                pixels += words[at + OCCL_FIRST + i];
            }
            OcclState &st = occl_[asked[i].key];
            if (frame >= st.tested) {
                st.tested = frame;
                st.hidden = pixels ? 0 : uint8_t(std::min(255, st.hidden + 1));
            }
            uint64_t &tested = occl_owner_tested_[asked[i].owner];
            tested = std::max(tested, frame);
            if (pixels) {
                uint64_t &seen = occl_owner_seen_[asked[i].owner];
                seen = std::max(seen, frame);
            }
            counts_.occl_answers++;
            counts_.occl_hidden += pixels == 0;
        }
        occl_asked_[slot].clear();
        if (occl_.size() > 8192) { // (a map's worth many times over: what is long gone let go)
            for (auto it = occl_.begin(); it != occl_.end();) {
                it = counts_.shown - it->second.tested > 600 ? occl_.erase(it) : std::next(it);
            }
            occl_owner_tested_.clear();
            occl_owner_seen_.clear();
        }
    }
    // A box (middle, half size, w) in each of a skinned draw's two spaces, drawn under the count `index` writing
    // nothing, by the set-up s's place: false when it cannot be (a corner at or behind the eye: the eye is in it)
    bool occl_box(const float (*box)[6], uint8_t sets, float w, const float (*vm)[16], const Setup &s, OcclDraw &o) {
        float corners[2][8][4];
        int boxes = 0;
        for (int set = 0; set < 2; set++) {
            if (!(sets & (1 << set))) {
                continue;
            }
            float rows[4][4];
            clip_rows(vm[set], s, rows);
            for (int c = 0; c < 8; c++) {
                const float p[4] = {box[set][0] + ((c & 1) ? 1.1f : -1.1f) * box[set][3],
                                    box[set][1] + ((c & 2) ? 1.1f : -1.1f) * box[set][4],
                                    box[set][2] + ((c & 4) ? 1.1f : -1.1f) * box[set][5], w};
                for (int r = 0; r < 4; r++) {
                    corners[boxes][c][r] = rows[r][0] * p[0] + rows[r][1] * p[1] + rows[r][2] * p[2] + rows[r][3] * p[3];
                }
                if (!(corners[boxes][c][3] > 1e-3f)) {
                    return false;
                }
            }
            boxes++;
        }
        if (!boxes) {
            return false;
        }
        static const uint8_t faces[36] = {0, 1, 3, 0, 3, 2, 4, 6, 7, 4, 7, 5, 0, 4, 5, 0, 5, 1,
                                          2, 3, 7, 2, 7, 6, 0, 2, 6, 0, 6, 4, 1, 5, 7, 1, 7, 3};
        uint8_t *v = static_cast<uint8_t *>(take_prims(uint32_t(boxes) * 36 * PRIM_VERTEX, 4));
        if (!v) {
            return false;
        }
        for (int b = 0; b < boxes; b++) {
            for (int i = 0; i < 36; i++) {
                float f[8] = {};
                memcpy(f, corners[b][faces[i]], 16);
                memcpy(v + size_t(b * 36 + i) * PRIM_VERTEX, f, PRIM_VERTEX);
            }
        }
        Setup ps = s;
        ps.variant = 0;
        ps.texture = nullptr;
        ps.stencil = 0;
        ps.zwrite = false;
        ps.blend = blend_of(SCE_GXM_BLEND_FUNC_NONE, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_COLOR_MASK_NONE);
        tape_pause(8);
        bool drawn = false;
        if (apply(ps, prim_program_, 0) && occl_before(o)) {
            stream(v);
            checked(draw_call(prim_indices_, uint32_t(boxes) * 36, false), "sceGxmDraw (a box: is it seen?)");
            occl_test_end(o.index);
            counts_.occl_boxes++;
            drawn = true;
        }
        tape_resume(8);
        vertex_uniforms_ = false;
        return drawn;
    }

    // The answers of the scenes that are done
    void vis_poll() {
        for (int slot = 0; slot < SCREENS; slot++) {
            Vis &v = vis_[slot];
            if (!v.pending || int32_t(notify_[v.arena] - v.want) < 0) {
                continue;
            }
            v.pending = false;
            // (a count for each core, a stride apart: every place a core's could be is added up)
            uint32_t passed = 0, in_frame = 0, proof = 0;
            const uint32_t *words = vis_buffer(slot);
            for (uint32_t at = 0; at < VIS_BYTES / 4; at += VIS_STRIDE / 4) {
                passed += words[at + 1];
                in_frame += words[at + 2];
                proof += words[at + 3];
            }
            if (proof == 0) {
                counts_.vis_none++;
                occl_asked_[slot].clear();
                v.water = false;
                continue;
            }
            occl_answer(slot, v.frame, words);
            if (!v.water) {
                continue;
            }
            v.water = false;
            vis_tested_ = std::max(vis_tested_, v.frame);
            static const bool log = getenv("KF4_VITA_VIS_LOG") != nullptr;
            if (log) {
                fprintf(stderr, "[vita gs] water seen? frame %llu: %u pixels showed, %u in the frame\n", (unsigned long long)v.frame,
                        passed, in_frame);
            }
            if (passed && in_frame) {
                vis_passed_ = std::max(vis_passed_, v.frame);
                counts_.vis_passed++;
            } else {
                counts_.vis_hidden += in_frame != 0;
                counts_.vis_out += in_frame == 0;
            }
        }
    }

    // A float's whole part, held within an int's range (the chip's own conversion does; C leaves it open)
    static int32_t whole_of(float f) { return f >= 2147483648.0f ? INT32_MAX : f <= -2147483648.0f ? INT32_MIN : int32_t(f); }

    // The reflection's rippled water (RD_PROGRAM_RIPPLE: port/render/ripple.hpp says what the game's
    // Wobble_DrawRippledModel does): each block of the part a strip as the EE sends it, its vertices made here, on
    // the CPU, in the EE's arithmetic for the places and plain floats for S and T, and given to the packet reader:
    // PRIM 0x54, then S, T and Q, and XYZ2 with its ADC, a vertex. The strip reads the reflection's buffer by where
    // on the screen the water's point, lifted by the frame's sine, is.
    void draw_ripple(const RdDraw &d, const RdCamera &cam, const TapeCamera *tc) {
        Stage stage(ST_WATER);
        // (a place in plain floats: the EE's, bit by bit, took 8 to 9 ms of a frame at map 14's pond. It is at most a
        // sixteenth of a pixel from it. KF4_VITA_WATER_EXACT=1: the EE's)
        static const bool exact = getenv("KF4_VITA_WATER_EXACT") != nullptr;
        auto place = [](const RippleRecord &r, float x, float y, float z) {
            if (exact) {
                return ripple_place(r, x, y, z);
            }
            const float *m = r.vertex;
            const float w = m[3] * x + m[7] * y + m[11] * z + m[15];
            const float q = (w != 0.0f ? 1.0f / w : 3.0e38f) * 16.0f;
            RipplePlace at;
            at.x = whole_of((m[0] * x + m[4] * y + m[8] * z + m[12]) * q);
            at.y = whole_of((m[1] * x + m[5] * y + m[9] * z + m[13]) * q);
            at.z = whole_of((m[2] * x + m[6] * y + m[10] * z + m[14]) * q) >> 4;
            return at;
        };
        counts_.draws++;
        counts_.ripples++;
        RippleRecord k = ripple_record(d, cam);
        // (the reflection the frame before drew, used again (NativeDraw_KeepReflection): looked up where that frame's
        // camera saw the water's point. On the water's plane that is a map of the screen onto the old one, straight
        // in S, T and Q when Q is the old w over the new)
        const bool kept = mirror_cam_ok_ && memcmp(mirror_cam_.world_screen, cam.world_screen, sizeof(cam.world_screen)) != 0;
        RippleRecord old;
        if (kept) {
            old = ripple_record(d, mirror_cam_);
            counts_.mirror_kept++;
        }
        // (its pixels are a buffer's of our own: textures the game sent since to the same place in the GS's memory are
        // not in them. The buffer again while the water is drawn, the camera moved or not)
        int revived = -1;
        for (int i = SCREENS; i < SNAPSHOT && mirror_cam_ok_; i++) {
            if (screens_[i].pixels && screens_[i].fbp == 350 && screens_[i].fbw == 4 && !screens_[i].live) {
                counts_.mirror_dead++;
                screens_[i].live = true;
                revived = i;
            }
        }
        state_changed();
        water_now_ = true;
        const bool widen = tc && tc->moves && !cams_cut_ && tape_live_;
        float before[16];
        if (widen) {
            water_move(cam, *tc);
            moved(tc->before, k.vertex, before);
        }
        if (log_targets_) {
            const GsRegisterFile &r = front_.registers();
            note_once(mix(r.reg[gs_reg::rgbaq], r.reg[gs_reg::tex0_1]),
                      "the reflection's water: RGBAQ 0x%llx, TEX0_1 0x%llx, ALPHA_1 0x%llx, TEST_1 0x%llx, FRAME_1 0x%llx, ZBUF_1 0x%llx, "
                      "CLAMP_1 0x%llx, TEX1_1 0x%llx, TEXA 0x%llx, FOGCOL 0x%llx",
                      (unsigned long long)r.reg[gs_reg::rgbaq], (unsigned long long)r.reg[gs_reg::tex0_1],
                      (unsigned long long)r.reg[gs_reg::alpha_1], (unsigned long long)r.reg[gs_reg::test_1],
                      (unsigned long long)r.reg[gs_reg::frame_1], (unsigned long long)r.reg[gs_reg::zbuf_1],
                      (unsigned long long)r.reg[gs_reg::clamp_1], (unsigned long long)r.reg[gs_reg::tex1_1],
                      (unsigned long long)r.reg[gs_reg::texa], (unsigned long long)r.reg[gs_reg::fogcol]);
        }
        ViewPlanes planes, planes_before;
        for (const auto &mesh : fetched_) {
            uint32_t n = uint32_t(mesh->vertices.size() / 16);
            if (mesh->format != RD_VF_PACKED16 || n == 0) {
                continue;
            }
            // (a block wholly out of view makes no vertex: each is three places in the EE's arithmetic, and a map's
            // water is some thirty blocks, 12 ms a frame at map 9 with none of it in the frame)
            if (cull_) {
                auto box = ripple_boxes_.find(mesh->id);
                if (box == ripple_boxes_.end()) {
                    float lo[3], hi[3];
                    const int32_t *const words = mesh->vertices.all(mesh_words_);
                    for (uint32_t v = 0; v < n; v++) {
                        const int32_t *q = words + size_t(v) * 16;
                        for (int i = 0; i < 3; i++) {
                            lo[i] = v ? std::min(lo[i], float(q[i])) : float(q[i]);
                            hi[i] = v ? std::max(hi[i], float(q[i])) : float(q[i]);
                        }
                    }
                    if (ripple_boxes_.size() > 4096) {
                        ripple_boxes_.clear();
                    }
                    box = ripple_boxes_.emplace(mesh->id, std::array<float, 6>{(lo[0] + hi[0]) * 0.5f, (lo[1] + hi[1]) * 0.5f,
                                                                               (lo[2] + hi[2]) * 0.5f, (hi[0] - lo[0]) * 0.5f + 1.0f,
                                                                               (hi[1] - lo[1]) * 0.5f + 1.0f,
                                                                               (hi[2] - lo[2]) * 0.5f + 1.0f}).first;
                }
                view_planes(k.vertex, front_.registers(), planes);
                bool out = planes.outside(box->second.data(), 1.0f);
                if (out && widen) { // (or in the frame before's: the picture between sees some of it)
                    view_planes(before, front_.registers(), planes_before);
                    out = planes_before.outside(box->second.data(), 1.0f);
                }
                if (out) {
                    counts_.ripples_culled++;
                    continue;
                }
            }
            // (each vertex's place once: its ADC is ripple_adc's, a place of its own or of the two before out of bounds)
            ripple_places_.resize(n);
            ripple_adc_.resize(n);
            const int32_t *const words = mesh->vertices.all(mesh_words_);
            uint32_t window = 0;
            bool past = false;
            for (uint32_t v = 0; v < n; v++) {
                const int32_t *q = words + size_t(v) * 16;
                RipplePlace at = place(k, float(q[0]), float(q[1]), float(q[2]));
                ripple_places_[v] = at;
                const bool out = uint32_t(at.z) > 0xFFFF0u || ((at.x | at.y) & int32_t(0xFFFF0000u)) != 0;
                past = past || out;
                window |= out;
                ripple_adc_[v] = window != 0 || (uint32_t(q[7]) & 0x8000u) != 0;
                window = (window << 1) & 7;
            }
            // (a block in view with points past the GS's range: its triangles there are not drawn, and say nothing of
            // whether the water is on the screen. Looking down at the water at one's feet every triangle near has such a
            // point, now and then all of those in the frame: it is taken as seen, by both of water_unseen's rules. Else
            // the reflection was left out for a few frames and came back from a cleared buffer, the water flickering)
            if (past) {
                water_near_ = water_seen_ = counts_.shown;
            }
            front_.write_packed_tag(0x54);
            int32_t was[2][2] = {};
            for (uint32_t v = 0; v < n; v++) {
                const int32_t *q = words + size_t(v) * 16;
                RipplePlace at = ripple_places_[v];
                if (!ripple_adc_[v] && v >= 2) {
                    // (a triangle kicked: on the screen when its box reaches the frame, 640 by 448 from 0x6C00, 0x7200)
                    int32_t x0 = std::min(at.x, std::min(was[0][0], was[1][0])), x1 = std::max(at.x, std::max(was[0][0], was[1][0]));
                    int32_t y0 = std::min(at.y, std::min(was[0][1], was[1][1])), y1 = std::max(at.y, std::max(was[0][1], was[1][1]));
                    if (x1 >= 0x6C00 && x0 <= 0x6C00 + 640 * 16 && y1 >= 0x7200 && y0 <= 0x7200 + 448 * 16) {
                        water_seen_ = counts_.shown;
                    }
                }
                was[0][0] = was[1][0];
                was[0][1] = was[1][1];
                was[1][0] = at.x;
                was[1][1] = at.y;
                int32_t i = int32_t(uint32_t(q[0]) + uint32_t(q[2]));
                uint32_t cube = uint32_t(i) * uint32_t(i) * uint32_t(i);
                uint32_t sine = (int32_t(cube) < 0 ? 0u - cube : cube) & 31u;
                RipplePlace lifted = place(k, float(q[0]), float(q[1]) + k.sines[sine] * 5.0f, float(q[2]));
                float st[2] = {float(lifted.x - 0x6C00) / 10240.0f, float(lifted.y - 0x7200) / 7168.0f};
                uint32_t sb, tb, qb = 0x3F800000u;
                if (kept) {
                    const float x = float(q[0]), y = float(q[1]), z = float(q[2]), ly = y + k.sines[sine] * 5.0f;
                    auto row = [&](const float *m, int r, float py) { return m[r] * x + m[4 + r] * py + m[8 + r] * z + m[12 + r]; };
                    const float wn = row(k.vertex, 3, y), wo = row(old.vertex, 3, ly);
                    if (wn > 0.0f && wo > 0.0f) {
                        const float over = 1.0f / wn, by = wo * over;
                        st[0] = (row(old.vertex, 0, ly) * over * 16.0f - 27648.0f * by) / 10240.0f;
                        st[1] = (row(old.vertex, 1, ly) * over * 16.0f - 29184.0f * by) / 7168.0f;
                        memcpy(&qb, &by, 4);
                    } else {
                        counts_.mirror_behind += !ripple_adc_[v];
                    }
                }
                memcpy(&sb, &st[0], 4);
                memcpy(&tb, &st[1], 4);
                front_.write_packed_qword(0x2, sb | uint64_t(tb) << 32, qb);
                // (Z a little less: the map draws its water's colour after this, a mesh in the same plane, which on the GS
                // has the same whole Z and passes its test of at least as near. Here that mesh's Z is the chip's own
                // sum, a few units to either side, and it lost to this strip in patches)
                front_.write_packed_qword(0x5, uint32_t(at.x) | uint64_t(uint32_t(at.y)) << 32,
                                          uint32_t(std::max(at.z - 16, 0)) | uint64_t(ripple_adc_[v] ? 0x8000u : 0u) << 32);
            }
        }
        state_changed();
        if (revived >= 0) {
            flush_prims();
            screens_[revived].live = false;
        }
        water_now_ = water_moves_ = false;
    }

    // The weapon's trail (RD_PROGRAM_GS_STRIP: the game's own strip of colours and places, as it sends it to the
    // GS): each batch's tag's PRIM, then RGBAQ and XYZ2 a vertex, given to the packet reader
    void draw_gs_strip() {
        counts_.draws++;
        counts_.gs_strips++;
        state_changed();
        for (const auto &mesh : fetched_) {
            if (mesh->format != RD_VF_GS_STRIP) {
                continue;
            }
            for (const RdBatch &b : mesh->batches) {
                front_.write_packed_tag((b.tag[0] >> 47) & 0x7FF);
                for (uint32_t k = 0; k < b.count; k++) {
                    int32_t room[8];
                    const int32_t *v = mesh->vertices.words(size_t(b.first + k) * 8, 8, room);
                    front_.write_packed_qword(0x1, uint32_t(v[0]) | uint64_t(uint32_t(v[1])) << 32,
                                              uint32_t(v[2]) | uint64_t(uint32_t(v[3])) << 32);
                    front_.write_packed_qword(0x5, uint32_t(v[4]) | uint64_t(uint32_t(v[5])) << 32,
                                              uint32_t(v[6]) | uint64_t(uint32_t(v[7])) << 32);
                }
            }
        }
        state_changed();
    }

    // ---- The skinned models (program 0x280) ---------------------------------------------------------------
    // A batch's vertices as the chip reads them
    void skin_vertices(const RdMeshData &m, const RdBatch &b, float *out) {
        const int32_t *first = m.vertices.all(mesh_words_) + size_t(b.first) * 20; // (floats: where they are, if not all 0)
        float colour0[4], colour1[4];
        memcpy(colour0, first + 12, 16);
        memcpy(colour1, first + (b.count > 1 ? 20 : 0) + 12, 16);
        for (uint32_t k = 0; k < b.count; k++) {
            const int32_t *v = first + size_t(k) * 20;
            float f[16];
            memcpy(f, v, 64);
            float *o = out + size_t(k) * 16;
            counts_.skinned_odd += f[10] != 1.0f;
            o[0] = f[0];
            o[1] = f[1];
            o[2] = f[2];
            o[3] = f[3]; // (1 but for a few models of one triangle, whose w is 0)
            o[4] = f[4];
            o[5] = f[5];
            o[6] = f[6];
            o[7] = float(v[16]);
            o[8] = f[8];
            o[9] = f[9];
            o[10] = f[15];
            o[11] = colour1[3];
            o[12] = colour0[0];
            o[13] = colour0[1];
            o[14] = colour0[2];
            o[15] = ((uint32_t(v[11]) & 0xFFFF) != 0 ? 2.0f : 0.0f) + (v[17] != 0 ? 1.0f : 0.0f);
        }
    }

    // A skinned mesh in the chip's memory: 64 bytes a vertex, four of four floats (skin_vertex_source): the place;
    // the normal and the vertex's number in its batch; S, T, its alpha and the alpha of the batch's second vertex; the
    // batch's first colour (not read: the shader's note), then twice the vertex's matrix set plus the set of its point
    // lights. A run: the batches
    // in a row with the same registers and PRIM for both passes.
    GpuMesh &skin_mesh_of(const RdMeshData &m) {
        if (GpuMesh *recent = meshes_recent_.find(m.id)) {
            recent->used = uint32_t(counts_.scenes);
            return *recent;
        }
        auto it = meshes_.find(m.id);
        if (it != meshes_.end()) {
            it->second.used = uint32_t(counts_.scenes);
            meshes_recent_.put(m.id, &it->second);
            return it->second;
        }
        GpuMesh &g = meshes_[m.id];
        g.used = uint32_t(counts_.scenes);
        uint32_t n = uint32_t(m.vertices.size() / 20), triangles = 0;
        for (const RdBatch &b : m.batches) {
            triangles += uint32_t(b.triangles.size() / 3);
        }
        if (n == 0 || n > 64000 || triangles == 0) {
            counts_.meshes_refused += n > 64000;
            return g;
        }
        float *out = static_cast<float *>(take_mesh(n * SKIN_VERTEX, 16));
        uint16_t *index = static_cast<uint16_t *>(take_mesh(triangles * 6, 4));
        if (!out || !index) {
            reset_wanted_ = true;
            meshes_.erase(m.id);
            meshes_recent_.forget();
            return no_mesh_; // (in no kept list: it was made in this call)
        }
        g.vertices = reinterpret_cast<uint8_t *>(out);
        g.vertex_bytes = n * SKIN_VERTEX;
        g.index_bytes = triangles * 6;
        g.indices = index;
        uint32_t at = 0;
        for (size_t bi = 0; bi < m.batches.size(); bi++) {
            const RdBatch &b = m.batches[bi];
            skin_vertices(m, b, out + size_t(b.first) * 16);
            bool joins = false;
            if (!g.runs.empty()) {
                const RdBatch &head = m.batches[g.runs.back().batch];
                joins = b.ad == head.ad && ((b.tag[0] >> 47) & 0x7FF) == ((head.tag[0] >> 47) & 0x7FF) &&
                        b.sphere == head.sphere &&
                        (!b.sphere || (b.ad2 == head.ad2 && ((b.tag2[0] >> 47) & 0x7FF) == ((head.tag2[0] >> 47) & 0x7FF)));
            }
            if (!joins) {
                g.runs.push_back({uint32_t(bi), at, 0});
            }
            Run &run = g.runs.back();
            for (uint32_t k = 0; k < b.count; k++) {
                const float *o = out + size_t(b.first + k) * 16;
                run.add(o[15] >= 2.0f ? 1 : 0, o[0], o[1], o[2]);
                run.add_w(o[3]);
            }
            for (uint8_t t : b.triangles) {
                index[at++] = uint16_t(b.first + t);
            }
            run.index_count = at - run.first_index;
        }
        g.finish(m, op_pool_);
        g.ok = true;
        counts_.meshes++;
        counts_.mesh_bytes += n * SKIN_VERTEX + triangles * 6;
        return g;
    }

    // A part's meshes as one, made when first met. The game's models are strips of ten triangles or so, each its
    // texture's pass and then its shine's, the state changed at every one: 1000 draws of a Vita's thread for a room
    // with a few people. Here the batches of one set-up are drawn at once, the first passes first and the shines
    // after. The shine passes the depth test where its own surface is the nearest, so on a solid model the pixels
    // are the same; one that is seen through is drawn mesh by mesh, in the game's order (draw_skinned).
    // (Eight places for each hash: with two, three creatures' parts that fell on the same two were made again every frame,
    // each time in new memory, until the models' memory was full and all of it was let go: a frame of 300 ms.)
    SkinList &skin_list_of(const RdHeld &held) {
        uint32_t h = held.count * 0x9E3779B1u;
        for (uint32_t i = 0; i < held.count; i++) {
            h = (h ^ uint32_t(uintptr_t(held.meshes[i]) >> 3)) * 0x85EBCA6Bu;
        }
        constexpr uint32_t ways = 8;
        SkinList *const set = &skin_lists_[(h ^ (h >> 15)) & (LISTS - 1) & ~(ways - 1)];
        const uint32_t now = uint32_t(counts_.scenes);
        SkinList *oldest = set;
        for (uint32_t w = 0; w < ways; w++) {
            SkinList &l = set[w];
            if (!l.valid) {
                oldest = oldest->valid ? &l : oldest;
                continue;
            }
            bool same = l.hash == h && l.meshes.size() == held.count;
            for (uint32_t i = 0; same && i < held.count; i++) {
                same = l.meshes[i].get() == held.meshes[i];
            }
            if (same) {
                l.used = now;
                return l;
            }
            if (oldest->valid && now - l.used > now - oldest->used) {
                oldest = &l;
            }
        }
        make_skin_list(*oldest, held);
        oldest->hash = h;
        oldest->used = now;
        return *oldest;
    }

    // Whether what is behind shows through a draw somewhere: a blend that is not source over, or one by a texture's
    // alpha that is not the GS's 1 all over
    static bool soft_group(const Setup &s) {
        constexpr uint32_t over = SCE_GXM_BLEND_FUNC_ADD << 4 | SCE_GXM_BLEND_FACTOR_SRC_ALPHA << 8 |
                                  SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA << 12;
        if (!s.draw || (s.blend >> 4 & 0xF) == SCE_GXM_BLEND_FUNC_NONE) {
            return false;
        }
        return (s.blend & ~0xFu) != over || (s.variant & F_AFIX) ||
               ((s.variant & F_TME) && (s.variant & F_TCC) && s.texture && s.texture->soft);
    }

    static void order_groups(SkinList &l) {
        l.order.clear();
        for (int pass = 0; pass < 3; pass++) {
            for (uint32_t i = 0; i < l.groups.size(); i++) {
                const SkinGroup &g = l.groups[i];
                if ((l.groups[g.base].soft ? 2 : g.shine ? 1 : 0) == pass) {
                    l.order.push_back(uint8_t(i));
                }
            }
        }
    }

    void make_skin_list(SkinList &l, const RdHeld &held) {
        if (l.vertices) { // (another's place, which the chip may still be drawing)
            later_.push_back({l.vertices, l.vertex_bytes, uint32_t(counts_.scenes)});
            later_.push_back({l.indices, l.index_bytes, uint32_t(counts_.scenes)});
        }
        l = SkinList();
        l.valid = true;
        counts_.skin_lists_made++;
        uint32_t vertices = 0, indices = 0;
        for (uint32_t i = 0; i < held.count; i++) {
            const RdMeshData &m = *held.meshes[i];
            l.meshes.push_back(m.shared_from_this());
            if (m.format != RD_VF_FLOAT_SKIN) {
                counts_.skin_lists_left++;
                return;
            }
            vertices += uint32_t(m.vertices.size() / 20);
            for (const RdBatch &b : m.batches) {
                indices += uint32_t(b.triangles.size()) * (b.sphere ? 2 : 1);
            }
        }
        if (vertices == 0 || vertices > 64000 || indices == 0) {
            return;
        }
        // The registers as the batches write them one after the other, by the last value of each. The palette is the
        // last TEX0 written's, whatever the order, when all load theirs always (CLD 1), or all by CBP0 (CLD 2, and 4:
        // only when it is another than CBP0's), as the game's do, or all by CBP1 (3 and 5); only such lists are taken
        struct Write {
            uint32_t address;
            uint64_t value;
            uint32_t when;
        };
        std::vector<Write> state;
        uint32_t when = 0, loads = 0;
        bool plain = true;
        auto write = [&](uint64_t address, uint64_t value) {
            const uint32_t a = uint32_t(address);
            if (a == gs_reg::texflush || a == 0x0F) {
                return;
            }
            if (a == gs_reg::tex0_1 || a == gs_reg::tex0_2) {
                static const uint32_t kinds[8] = {0, 1, 2, 3, 2, 3, 4, 4};
                const uint32_t load = kinds[bits(value, 61, 3)];
                if (load != 0) {
                    plain = plain && (loads == 0 || loads == load) && load != 4;
                    loads = load;
                } else {
                    plain = plain && !indexed_psm(bits(value, 20, 6));
                }
                plain = plain && bits(value, 55, 1) == 0; // (CSM2 reads TEXCLUT too)
            } else if (a != gs_reg::prim && (!state_register(a) || address > 0xFF)) {
                // (the mipmaps' places are read by no set-up: kept for what the list leaves. Anything else is not known here)
                plain = plain && (a == 0x34 || a == 0x35 || a == 0x36 || a == 0x37);
            }
            for (Write &w : state) {
                if (w.address == a) {
                    w.value = value;
                    w.when = when++;
                    return;
                }
            }
            state.push_back({a, value, when++});
        };
        struct Found {
            std::vector<uint64_t> key;
            std::vector<RegOp> ops;
            std::vector<uint16_t> index;
            SkinGroup group;
        };
        std::vector<Found> found;
        std::vector<uint64_t> key;
        uint32_t base_now = 0;
        auto group_of = [&](uint32_t prim, bool shine) -> uint32_t {
            // (the PRIM's context's registers, and those of no context)
            const uint32_t c = bits(prim, 9, 1);
            key.assign(1, uint64_t(prim) | uint64_t(shine ? base_now + 1 : 0) << 32);
            std::vector<Write> here;
            for (const Write &w : state) {
                const uint32_t a = w.address;
                const bool global = a == gs_reg::fogcol || a == gs_reg::texa || a == gs_reg::prmodecont || a == gs_reg::prmode;
                // (the context's: of each pair the first is context 1's)
                const bool first = a == gs_reg::tex0_1 || a == gs_reg::tex1_1 || a == gs_reg::clamp_1 || a == gs_reg::xyoffset_1 ||
                                   a == gs_reg::alpha_1 || a == gs_reg::test_1 || a == gs_reg::frame_1 || a == gs_reg::zbuf_1 ||
                                   a == gs_reg::scissor_1 || a == gs_reg::fba_1;
                const bool second = !global && !first && state_register(a);
                if (global || (c ? second : first)) {
                    here.push_back(w);
                }
            }
            std::sort(here.begin(), here.end(), [](const Write &x, const Write &y) { return x.address < y.address; });
            // (how TEX0 loads its palette is no difference; a group with one that loads always does)
            constexpr uint64_t cld = uint64_t(7) << 61;
            const uint32_t tex0 = c ? gs_reg::tex0_2 : gs_reg::tex0_1;
            uint64_t texture = 0;
            for (const Write &w : here) {
                key.push_back(w.address);
                key.push_back(w.address == tex0 ? w.value & ~cld : w.value);
                texture = w.address == tex0 ? w.value : texture;
            }
            for (Found &f : found) {
                if (f.key == key) {
                    for (RegOp &op : f.ops) {
                        if (op.address == tex0 && bits(texture, 61, 3) == loads) {
                            op.value = texture;
                        }
                    }
                    return uint32_t(&f - found.data());
                }
            }
            Found f;
            f.key = key;
            for (const Write &w : here) {
                add_op(f.ops, w.address, w.value);
            }
            add_op(f.ops, gs_reg::prim, prim);
            f.group.prim = uint16_t(prim);
            f.group.shine = shine;
            f.group.base = shine ? base_now : uint32_t(found.size());
            found.push_back(std::move(f));
            return uint32_t(found.size() - 1);
        };
        auto reach = [](float (*to)[6], uint8_t &sets, int set, const float *o) {
            float *b = to[set];
            for (int k = 0; k < 3; k++) {
                b[k] = sets & (1 << set) ? std::min(b[k], o[k]) : o[k];
                b[k + 3] = sets & (1 << set) ? std::max(b[k + 3], o[k]) : o[k];
            }
            sets |= uint8_t(1 << set);
        };
        float *out = static_cast<float *>(take_mesh(vertices * SKIN_VERTEX, 16));
        uint16_t *index = static_cast<uint16_t *>(take_mesh(indices * 2, 4));
        if (!out || !index) {
            reset_wanted_ = true; // (which lets go of skin_lists_ too)
            return;
        }
        std::vector<float> copy; // (the chip's memory is slow to read)
        uint32_t base = 0;
        for (const auto &mesh : l.meshes) {
            const RdMeshData &m = *mesh;
            const uint32_t n = uint32_t(m.vertices.size() / 20);
            copy.assign(size_t(n) * 16, 0.0f);
            for (const RdBatch &b : m.batches) {
                skin_vertices(m, b, &copy[size_t(b.first) * 16]);
                l.fogcol = l.fogcol || b.start != RD_PROGRAM_CONTINUE;
                for (int pass = 0; pass < (b.sphere ? 2 : 1); pass++) {
                    const RdArray<uint64_t> &ad = pass ? b.ad2 : b.ad;
                    for (size_t i = 0; i + 1 < ad.size(); i += 2) {
                        write(ad[i], ad[i + 1]);
                    }
                    const uint32_t prim = uint32_t((pass ? b.tag2[0] : b.tag[0]) >> 47) & 0x7FF;
                    write(gs_reg::prim, prim);
                    // (some parts end in a strip of zeros, w too: all of it on one point, so nothing is drawn of it, but the
                    // registers it writes stay)
                    const bool nothing = std::all_of(b.triangles.begin(), b.triangles.end(), [&](uint8_t t) {
                        const float *o = &copy[size_t(b.first + t) * 16];
                        return o[0] == 0.0f && o[1] == 0.0f && o[2] == 0.0f && o[3] == 0.0f;
                    });
                    if (nothing) { // (or no triangles)
                        continue;
                    }
                    const uint32_t group = group_of(prim, pass != 0);
                    Found &f = found[group];
                    base_now = pass ? base_now : group;
                    f.group.batches++;
                    for (uint8_t t : b.triangles) {
                        f.index.push_back(uint16_t(base + b.first + t));
                    }
                    for (uint8_t t : b.triangles) { // (the points no triangle has are nothing, some with w 0)
                        const float *o = &copy[size_t(b.first + t) * 16];
                        const int set = o[15] >= 2.0f ? 1 : 0;
                        reach(f.group.box, f.group.sets, set, o);
                        reach(l.box, l.sets, set, o);
                        l.w = l.w == 0.0f ? o[3] : l.w;
                        plain = plain && o[3] == l.w && o[3] > 0.0f; // (else no box says where they are)
                    }
                }
            }
            memcpy(out + size_t(base) * 16, copy.data(), copy.size() * 4);
            base += n;
        }
        if (!plain || found.empty() || found.size() > 255) {
            give_mesh(out, vertices * SKIN_VERTEX); // (never drawn from)
            give_mesh(index, indices * 2);
            counts_.skin_lists_left++;
            return;
        }
        l.vertices = reinterpret_cast<uint8_t *>(out);
        l.indices = index;
        l.vertex_bytes = vertices * SKIN_VERTEX;
        l.index_bytes = indices * 2;
        uint32_t at = 0;
        for (Found &f : found) {
            memcpy(index + at, f.index.data(), f.index.size() * 2);
            f.group.first_index = at;
            f.group.index_count = uint32_t(f.index.size());
            at += f.group.index_count;
            f.group.ops = op_pool_.keep(f.ops);
            centred(f.group.box[0]);
            centred(f.group.box[1]);
            l.groups.push_back(f.group);
        }
        centred(l.box[0]);
        centred(l.box[1]);
        std::sort(state.begin(), state.end(), [](const Write &x, const Write &y) { return x.when < y.when; });
        std::vector<RegOp> net;
        for (const Write &w : state) {
            add_op(net, w.address, w.value);
        }
        l.net = op_pool_.keep(net);
        l.net_count = uint32_t(net.size());
        l.ok = true;
        counts_.mesh_bytes += vertices * SKIN_VERTEX + indices * 2;
        tell_box(l);
    }

    // For the game's thread: creatures wholly out of view are not sent (rd_skin_box_get)
    void tell_box(SkinList &l) {
        std::vector<RdMesh> ids(l.meshes.size());
        for (size_t i = 0; i < ids.size(); i++) {
            ids[i] = l.meshes[i]->id;
        }
        rd_skin_box_put(ids.data(), uint32_t(ids.size()), l.sets, l.box, l.w);
        l.told = uint32_t(counts_.scenes);
    }
    // ... and shadows (NativeDraw_Shadow): the one box around all the list's meshes
    void tell_box(DrawList &l) {
        std::vector<RdMesh> ids(l.meshes.size());
        for (size_t i = 0; i < ids.size(); i++) {
            ids[i] = l.meshes[i]->id;
        }
        float box[2][6] = {};
        memcpy(box[0], l.box, sizeof(l.box));
        rd_skin_box_put(ids.data(), uint32_t(ids.size()), 1, box, l.w);
        l.told = uint32_t(counts_.scenes);
    }

    // VU1's set-up for a model matrix in plain floats. The vertex matrix: world to screen by the model
    static void vertex_matrix(const RdCamera &cam, const float *model, float vm[16]) {
        moved(&cam.world_screen[0][0], model, vm);
    }

    // The light directions' rows in the model's space, the point lights' places in it (falloff in w)
    static void light_maths(const RdDraw &d, const float *model, int points, float lights[3][4], float pp[16]) {
        const float *dir = &d.light_dir[0][0];
        float ld[16];
        moved(dir, model, ld);
        for (int i = 0; i < 3; i++) {
            lights[i][0] = ld[i];
            lights[i][1] = ld[4 + i];
            lights[i][2] = ld[8 + i];
            lights[i][3] = 0.0f;
        }
        memset(pp, 0, 16 * sizeof(float));
        for (int l = 0; l < points; l++) {
            float p[3] = {d.point_pos[l][0] - model[12], d.point_pos[l][1] - model[13], d.point_pos[l][2] - model[14]};
            pp[l * 4 + 0] = model[0] * p[0] - model[4] * p[1] - model[8] * p[2];
            pp[l * 4 + 1] = -model[1] * p[0] + model[5] * p[1] - model[9] * p[2];
            pp[l * 4 + 2] = -model[2] * p[0] - model[6] * p[1] + model[10] * p[2];
            pp[l * 4 + 3] = d.point_pos[l][3];
        }
    }

    // A part of a menu's model, whole (port/include/port/menu_model.h). The game draws its strips one after the other,
    // each with its shine after it. Here all that have the same registers are one draw, the shines after the strips, which
    // gives the same picture where nothing is seen through (a shine passes the depth test where its own surface is the
    // nearest); a part with a strip that is (soft_group) keeps the game's order.
    struct MenuGpu {
        const uint8_t *vertices = nullptr;
        const uint16_t *indices = nullptr;
    };
    void menu_registers(const PortMenuModel &d, const PortMenuStrip &strip, bool shine) {
        const uint32_t c = uint32_t(d.context);
        const uint64_t tex0 = shine ? strip.second_tex0 | uint64_t(1) << 35 : d.tex0;
        front_.write(gs_reg::tex1_2, 0x60);
        front_.write(gs_reg::tex0_1 + c, tex0);
        front_.write(gs_reg::clamp_2, 0);
        front_.write(gs_reg::texclut, 4);
        front_.write(gs_reg::alpha_1 + c, shine ? 9 : strip.alpha);
        front_.write(gs_reg::test_1 + c, 0x50000);
        front_.write(gs_reg::prim, uint32_t(strip.prim) | c << 9 | (shine ? 0x50 : 0));
    }
    void draw_menu_model(const PortMenuModel &d) {
        static const bool z32_steps = !getenv("KF4_VITA_GS_Z32") || atoi(getenv("KF4_VITA_GS_Z32")) != 0;
        Stage stage(ST_SKINNED);
        const PortMenuMesh &m = *d.mesh;
        MenuGpu &g = menu_meshes_[m.id];
        if (!g.vertices) {
            uint8_t *v = static_cast<uint8_t *>(take_mesh(m.vertex_count * MENU_VERTEX, 16));
            uint16_t *x = static_cast<uint16_t *>(take_mesh(m.index_count * 2, 4));
            if (!v || !x) {
                reset_wanted_ = true;
                return;
            }
            memcpy(v, m.vertices, size_t(m.vertex_count) * MENU_VERTEX);
            memcpy(x, m.indices, size_t(m.index_count) * 2);
            g = {v, x};
            counts_.meshes++;
            counts_.mesh_bytes += m.vertex_count * MENU_VERTEX + m.index_count * 2;
        }
        counts_.draws++;
        float vm[2][16];
        for (int set = 0; set < 2; set++) {
            memcpy(vm[set], d.screen[set], 64);
            for (int col = 0; col < 4; col++) {
                vm[set][col * 4] = vm[set][col * 4] * d.squeeze[0] + vm[set][col * 4 + 3] * d.squeeze[1];
            }
        }
        auto same = [](const PortMenuStrip &a, const PortMenuStrip &b, bool shine) {
            return a.prim == b.prim && (shine ? a.second_tex0 == b.second_tex0 : a.alpha == b.alpha);
        };
        // strips `first` to `end`, whose registers are the same
        auto draw = [&](uint32_t first, uint32_t end, bool shine, bool look) {
            const PortMenuStrip &a = m.strips[first], &z = m.strips[end - 1];
            const uint32_t count = z.first_index + z.index_count - a.first_index;
            menu_registers(d, a, shine);
            uint16_t place = 0;
            Setup made;
            const Setup &s = setup_of(place, front_.prim_in_effect(), made);
            if (look) {
                return soft_group(s);
            }
            if (count == 0 || !s.draw || !apply(s, menu_program_, 1)) {
                return false;
            }
            float rows[8][4], sphere[4][4] = {};
            clip_rows(vm[0], s, &rows[0]);
            clip_rows(vm[1], s, &rows[4]);
            if (z32_steps && s.zmax > 16777215.0f) {
                // (a depth of 32 bits: add_primitive's steps, for a Z of 4096 or more, as these models' is)
                for (int set = 0; set < 2; set++) {
                    for (int col = 0; col < 4; col++) {
                        constexpr double k = 16773119.0 / 4294963199.0;
                        rows[set * 4 + 2][col] = float(double(vm[set][col * 4 + 2]) * (k / 8388608.0) +
                                                       double(vm[set][col * 4 + 3]) * ((4096.0 - 4096.0 * k) / 8388608.0 - 1.0));
                    }
                }
            }
            for (int set = 0; set < 2; set++) {
                for (int row = 0; row < 2; row++) {
                    for (int col = 0; col < 3; col++) {
                        sphere[set * 2 + row][col] = d.world[set][col * 4 + row];
                    }
                }
            }
            const float tex[4] = {s.texture ? s.texture->sx : 0.0f, s.texture ? s.texture->sy : 0.0f, 0.0f, 0.0f};
            const float scale[4] = {shine || d.tinted ? 0.0f : 1.0f, shine ? 1.0f : 0.0f, 0.0f, 0.0f};
            float col[4] = {0.0f, 0.0f, 0.0f, shine ? 128.0f / 255.0f : 0.0f};
            for (int i = 0; i < 4 && d.tinted && !shine; i++) {
                col[i] = float(d.tint[i]) / 255.0f;
            }
            void *buffer = nullptr;
            checked(sceGxmReserveVertexDefaultUniformBuffer(context_, &buffer), "sceGxmReserveVertexDefaultUniformBuffer");
            tape_1(T_RESERVE_V);
            set(buffer, menu_program_.sets, 32, &rows[0][0]);
            set(buffer, menu_program_.sphere, 16, &sphere[0][0]);
            set(buffer, menu_program_.col, 4, col);
            set(buffer, menu_program_.scale, 4, scale);
            set(buffer, menu_program_.tex, 4, tex);
            counts_.vertex_uniforms++;
            stream(g.vertices);
            checked(draw_call(g.indices + a.first_index, count), "sceGxmDraw (a menu's model)");
            counts_.runs++;
            counts_.triangles += count / 3;
            return false;
        };
        auto all = [&](bool shine, bool look) {
            for (uint32_t i = 0, end; i < m.strip_count; i = end) {
                for (end = i + 1; end < m.strip_count && same(m.strips[i], m.strips[end], shine); end++) {
                }
                if ((!shine || m.strips[i].second_tex0) && draw(i, end, shine, look)) {
                    return true;
                }
            }
            return false;
        };
        if (!all(false, true)) {
            all(false, false);
            all(true, false);
        } else {
            for (uint32_t i = 0, end; i < m.strip_count; i = end) {
                for (end = i + 1; end < m.strip_count && !m.strips[i].second_tex0 && !m.strips[end].second_tex0 &&
                                  same(m.strips[i], m.strips[end], false);
                     end++) {
                }
                draw(i, end, false, false);
                if (m.strips[i].second_tex0) {
                    draw(i, end, true, false);
                }
            }
        }
        // (the registers as the last strip's packets leave them)
        const PortMenuStrip &last = m.strips[m.strip_count - 1];
        menu_registers(d, last, false);
        if (last.second_tex0) {
            menu_registers(d, last, true);
        }
        vertex_uniforms_ = false;
        state_changed();
    }

    // The size, in the GS's pixels, of the buffer context c draws into
    void frame_size(const GsRegisterFile &r, uint32_t c, float &gw, float &gh) const {
        uint64_t frame = r.reg[gs_reg::frame_1 + c], sc = r.reg[gs_reg::scissor_1 + c];
        uint32_t fbp = bits(frame, 0, 9), fbw = bits(frame, 16, 6);
        gw = GS_W;
        gh = lines_;
        if (screen_frame(fbp, fbw)) {
            return;
        }
        for (int i = SCREENS; i < SNAPSHOT; i++) {
            if (screens_[i].pixels && screens_[i].fbp == fbp && screens_[i].fbw == fbw) {
                gw = screens_[i].gw;
                gh = screens_[i].gh;
                return;
            }
        }
        gw = float(std::max(16u, std::min(bits(sc, 16, 11) + 1, fbw * 64)));
        gh = float(std::max(16u, bits(sc, 48, 11) + 1));
    }

    // The window the two contexts draw in (GS pixels, 2 more each way): left, top, right, bottom
    static void window_of(uint64_t o1, uint64_t o2, const float sizes[4], float out[4]) {
        const float x1 = float(bits(o1, 0, 16)) / 16.0f, x2 = float(bits(o2, 0, 16)) / 16.0f;
        const float y1 = float(bits(o1, 32, 16)) / 16.0f, y2 = float(bits(o2, 32, 16)) / 16.0f;
        out[0] = std::min(x1, x2) - 2.0f;
        out[1] = std::min(y1, y2) - 2.0f;
        out[2] = std::max(x1 + sizes[0], x2 + sizes[2]) + 2.0f;
        out[3] = std::max(y1 + sizes[1], y2 + sizes[3]) + 2.0f;
    }
    void window_of(const GsRegisterFile &r, float out[4]) const {
        float sizes[4];
        frame_size(r, 0, sizes[0], sizes[1]);
        frame_size(r, 1, sizes[2], sizes[3]);
        window_of(r.reg[gs_reg::xyoffset_1], r.reg[gs_reg::xyoffset_2], sizes, out);
    }

    // The view's planes for a vertex matrix vm (ViewPlanes), made again when an XYOFFSET changed: the window is the
    // frame's by either context's XYOFFSET, with two pixels more on each side; the far and near planes are left to the
    // chip. A box wholly outside one of them has no pixel in the frame: each is a straight inequality in the GS's x, y
    // and w, which are straight in the mesh's place.
    void view_planes(const float vm[16], const GsRegisterFile &r, ViewPlanes &v) const {
        uint64_t o1 = r.reg[gs_reg::xyoffset_1], o2 = r.reg[gs_reg::xyoffset_2];
        const uint64_t f1 = r.reg[gs_reg::frame_1], f2 = r.reg[gs_reg::frame_2];
        if (v.screens && v.offsets[0] == o1 && v.offsets[1] == o2 && v.frames[0] == f1 && v.frames[1] == f2 && v.lines == lines_) {
            return;
        }
        Stage stage(ST_PLANES);
        v.screens = screen_frame(bits(f1, 0, 9), bits(f1, 16, 6)) && screen_frame(bits(f2, 0, 9), bits(f2, 16, 6));
        v.frames[0] = f1;
        v.frames[1] = f2;
        v.lines = lines_;
        float sizes[4];
        frame_size(r, 0, sizes[0], sizes[1]);
        frame_size(r, 1, sizes[2], sizes[3]);
        if (v.offsets[0] == o1 && v.offsets[1] == o2 && memcmp(sizes, v.sizes, sizeof(sizes)) == 0) {
            return;
        }
        v.offsets[0] = o1;
        v.offsets[1] = o2;
        memcpy(v.sizes, sizes, sizeof(sizes));
        float edges[4];
        window_of(o1, o2, sizes, edges);
        const float left = edges[0], top = edges[1], right = edges[2], bottom = edges[3];
        for (int i = 0; i < 4; i++) {
            float x = vm[i * 4], y = vm[i * 4 + 1], w = vm[i * 4 + 3];
            v.n[0][i] = x - left * w;
            v.n[1][i] = right * w - x;
            v.n[2][i] = y - top * w;
            v.n[3][i] = bottom * w - y;
            v.n[4][i] = w;
        }
        for (int k = 0; k < 5; k++) {
            for (int i = 0; i < 3; i++) {
                v.a[k][i] = std::fabs(v.n[k][i]);
            }
        }
    }

    // ---- What is made ready before it is seen (game/native_draw/nd_ahead.c) -------------------------------------
    // The game names it at its frame's end. What needs the textures as they were just sent is made there; the rest is put
    // by, and made while this thread has nothing to do and the next vblank is far enough (ahead_some). Made where it was
    // named, at the frame's beginning, it held that frame's own picture up by as long as it took: up to 12 ms.
    struct Ahead {
        std::vector<std::shared_ptr<const RdMeshData>> meshes;
        uint32_t what = 0, us = 0;
    };

    void prepare_met(const RdHeld &held, const RdDraw &d) {
        static const bool by_idle = !getenv("KF4_VITA_AHEAD_IDLE") || atoi(getenv("KF4_VITA_AHEAD_IDLE")) != 0;
        if (d.id[2] == RD_PREPARE_WHOLE) {
            game_frame_++;
            whole_at_ = vblanks_;
            frame_whole();
            return;
        }
        const uint32_t textured = d.id[1] & RD_PREPARE_TEXTURES ? d.id[1] >> 8 : 0;
        if (held.count == 0) {
            return;
        }
        if (textured != 0 || !by_idle) {
            prepare(held, d.id[1], textured);
            if (!by_idle) {
                return;
            }
        }
        const bool skinned = held.meshes[0]->format == uint32_t(RD_VF_FLOAT_SKIN);
        const uint32_t us = held.count * (skinned ? 45 : 12);
        ahead_.push_back(Ahead());
        ahead_.back().what = d.id[1] & RD_PREPARE_LIST;
        ahead_.back().us = us;
        for (uint32_t i = 0; i < held.count; i++) {
            ahead_.back().meshes.push_back(held.meshes[i]->shared_from_this());
        }
        ahead_waiting_us.fetch_add(us, std::memory_order_relaxed);
    }

    // The game's frame has all its draws (the end of play's loop: the menus have no such mark). Its scene is ended now: the
    // chip begins it, rather than at the next vblank
    void frame_whole() {
        static const bool on = !getenv("KF4_VITA_END_EARLY") || atoi(getenv("KF4_VITA_END_EARLY")) != 0;
        if (!on || open_ < 0 || open_ >= SCREENS) {
            return;
        }
        flush_prims();
        if (split_open_ && split_slot_ == open_) {
            finish_split();
        }
        // (not into a buffer that is on the screen or queued for it, as one is that found no spare: the chip would begin on it
        // at once. The vblank ends that one, with the frame's own buffer queued by then and waited for: end_scene)
        if (open_ >= 0 && on_screen[screens_[open_].phys].load() > 0) {
            counts_.kept_open++;
            return;
        }
        if (open_ >= 0) {
            end_scene();
            counts_.ended_early++;
        }
    }

    // (the DMA controller's thread, with no work) One of those made, if there is time for it before the next vblank, whose
    // work is a picture. false: nothing was
    bool ahead_some() {
        if (ahead_.empty() || reset_wanted_) {
            return false;
        }
        const uint64_t past = now_us() - vsync_began_us_;
        const bool starved = ahead_starved_ > 20; // (vblanks with no room for any: one, whatever the time)
        // (a list of more than a thousand blocks is reckoned longer than any vblank has room for: begun with most of one left)
        if (!starved && past + std::min(ahead_.front().us, 13000u) + 700 > 16683) {
            return false;
        }
        ahead_starved_ = 0;
        const Ahead a = std::move(ahead_.front());
        ahead_.pop_front();
        ahead_waiting_us.fetch_sub(a.us, std::memory_order_relaxed);
        std::vector<const RdMeshData *> meshes;
        for (const auto &mesh : a.meshes) {
            meshes.push_back(mesh.get());
        }
        RdHeld held;
        held.meshes = meshes.data();
        held.count = uint32_t(meshes.size());
        prepare(held, a.what, 0);
        PORT_STAGE(ST_IDLE);
        return true;
    }

    // textured: which of the meshes (a bit each) have a texture not met before: found, and made, as their draws will
    void prepare(const RdHeld &held, uint32_t what, uint32_t textured) {
        // (not when little memory is left: a full one has everything let go and made again)
        const auto room = [&]() {
            return meshes_arena_.used + meshes_more_.used + MESH_MORE_BYTES < meshes_arena_.size + meshes_more_.size;
        };
        static const bool timed = getenv("KF4_AHEAD_LOG") != nullptr;
        const uint64_t from = timed ? now_us() : 0;
        int kind = 0;
        PORT_STAGE(ST_MESH);
        if (held.meshes[0]->format == uint32_t(RD_VF_FLOAT_SKIN)) { // (a part's, drawn together)
            kind = 3;
            if (skin_merge_ && keep_ && cull_ && room()) {
                counts_.meshes_ahead += held.count;
                if (!skin_list_of(held).ok) {
                    for (uint32_t i = 0; i < held.count && room(); i++) {
                        skin_mesh_of(*held.meshes[i]);
                    }
                }
            }
        } else if (what & RD_PREPARE_LIST) {
            kind = 2;
            if (merge_ && keep_ && room()) {
                merge_ahead(held);
            }
        } else {
            kind = textured != 0;
            for (uint32_t i = 0; i < held.count && room(); i++) {
                if ((textured == 0 || (i < 24 && textured >> i & 1)) && (held.meshes[i]->format == uint32_t(RD_VF_PACKED16) ||
                                                                         held.meshes[i]->format == uint32_t(RD_VF_SILHOUETTE))) {
                    const GpuMesh &g = mesh_of(*held.meshes[i]);
                    counts_.meshes_ahead++;
                    if (textured != 0 && keep_) {
                        textures_ahead(g);
                    }
                }
            }
        }
        if (timed) {
            const uint64_t took = now_us() - from;
            counts_.us_ahead[kind] += took;
            counts_.us_ahead_most[kind] = std::max(counts_.us_ahead_most[kind], took);
            counts_.ahead_blocks[kind] += held.count;
            for (uint32_t i = 0; i < held.count; i++) {
                counts_.ahead_bytes[kind] += held.meshes[i]->vertices.size() * 2;
            }
        }
    }

    // The textures a mesh of the next map is drawn with, found as its draws will find them: the registers of each run
    // written, its texture bound (game/native_draw/nd_ahead.c sent them before it). Not when little memory is left.
    void textures_ahead(const GpuMesh &g) {
        for (const Run &run : g.runs) {
            const GsRegisterFile &r = front_.registers();
            if (put_ops(run.ops, r.reg[gs_reg::fogcol])) {
                state_changed();
            }
            const uint32_t prim = front_.prim_in_effect(), c = bits(prim, 9, 1);
            if (!bits(prim, 4, 1) || textures_arena_.used + (4u << 20) > textures_arena_.size) {
                continue;
            }
            const uint64_t tex0 = r.reg[gs_reg::tex0_1 + c], misses = counts_.bind_misses;
            uint32_t down = 0;
            if (source_surface(bits(tex0, 0, 14), bits(tex0, 14, 6), down) < 0) {
                ahead_only_ = true;
                bind(r, c, 0, 0);
                ahead_only_ = false;
                counts_.textures_ahead += counts_.bind_misses - misses;
            }
        }
    }

    // A mesh wholly out of view: the registers as its runs would leave them (GpuMesh::net), nothing drawn
    void leave_out(const GpuMesh &g, const RdDraw &d) { leave_out(g.fogcol, g.net, g.net_count, d); }
    void leave_out(bool fogcol, OpSpan net, uint32_t net_count, const RdDraw &d) {
        Stage stage(ST_LEAVE);
        if (keep_) {
            bool changed = fogcol && front_.put(gs_reg::fogcol, d.fogcol);
            changed |= put_ops(net);
            if (changed) {
                state_changed();
            }
        } else {
            if (fogcol) {
                front_.write(gs_reg::fogcol, d.fogcol);
            }
            for (uint32_t i = 0; i < net.count; i++) {
                const RegOp op = op_pool_.ops[net.at + i];
                front_.write(op.address, op.value);
            }
        }
        counts_.ad_writes += net_count;
        counts_.meshes_culled++;
    }

    // A vertex matrix's rows taken on to clip space, as a mesh's (draw_native)
    void clip_rows(const float vm[16], const Setup &s, float rows[4][4]) const {
        const float ax = -(s.ofx - 0.5f) * (2.0f / s.gw) - 1.0f, ay = -(s.ofy - 0.5f) * (2.0f / s.gh) - 1.0f;
        for (int col = 0; col < 4; col++) {
            float x = vm[col * 4], y = vm[col * 4 + 1], z = vm[col * 4 + 2], w = vm[col * 4 + 3];
            rows[0][col] = x * (2.0f / s.gw) + w * ax;
            rows[1][col] = -(y * (2.0f / s.gh) + w * ay);
            rows[2][col] = z * (2.0f / s.zmax) - w;
            rows[3][col] = w;
        }
    }

    // A draw of program 0x280: each run's first pass, lit and tinted, then its sphere pass when it has one, each with
    // the registers VU1's run kicks before it (pcr_native.cpp's draw_280). VU1 leaves out the triangles with a corner
    // past its guard band; here the chip cuts them.
    void draw_skinned(const RdHeld &held, const RdDraw &d, const RdCamera &cam, uint64_t at, const TapeCamera *tc) {
        Stage stage(ST_SKINNED);
        counts_.draws++;
        counts_.skinned++;
        const bool unseen = reflection_unseen();
        publish_window(d, cam);
        int points = std::max(0, std::min(4, int(int16_t(d.point_count))));
        float vm[2][16], lights[6][4], pp[32], pc[16], sphere[4][4];
        vertex_matrix(cam, &d.model[0][0], vm[0]);
        vertex_matrix(cam, &d.parent[0][0], vm[1]);
        bool lights_made = false;
        // (the rest of the set-up, made when the draw's first run in view needs it)
        auto make_lights = [&]() {
            memset(pc, 0, sizeof(pc));
            for (int set = 0; set < 2; set++) {
                const float *model = set ? &d.parent[0][0] : &d.model[0][0];
                light_maths(d, model, points, &lights[set * 3], &pp[set * 16]);
                for (int row = 0; row < 2; row++) {
                    sphere[set * 2 + row][0] = d.turn[set][0][row];
                    sphere[set * 2 + row][1] = d.turn[set][1][row];
                    sphere[set * 2 + row][2] = d.turn[set][2][row];
                    sphere[set * 2 + row][3] = 0.0f;
                }
            }
            for (int l = 0; l < points; l++) {
                memcpy(&pc[l * 4], d.point_col[l], 12);
            }
            lights_made = true;
        };
        ViewPlanes planes[2], planes_before[2];
        // (out of view, as draw_native's `outside`: of the frame before's camera's too with pictures between)
        const bool widen = tc && tc->moves && !cams_cut_ && tape_live_;
        float vm_arm[2][16];
        const bool arm = tc && d.kind == RD_KIND_ARM && arm_between(d, cam, 2, vm_arm) && tape_live_;
        float vm_before[2][16];
        bool before_made = false;
        auto outside = [&](uint32_t sets, const float (*box)[6], float w) {
            view_planes(vm[0], front_.registers(), planes[0]);
            view_planes(vm[1], front_.registers(), planes[1]);
            if (!((!(sets & 1) || planes[0].outside(box[0], w)) && (!(sets & 2) || planes[1].outside(box[1], w)))) {
                return false;
            }
            if (!widen) {
                return true;
            }
            if (!before_made) {
                moved(tc->before, vm[0], vm_before[0]);
                moved(tc->before, vm[1], vm_before[1]);
                before_made = true;
            }
            view_planes(vm_before[0], front_.registers(), planes_before[0]);
            view_planes(vm_before[1], front_.registers(), planes_before[1]);
            return (!(sets & 1) || planes_before[0].outside(box[0], w)) && (!(sets & 2) || planes_before[1].outside(box[1], w));
        };
        const float *scale = d.colour[0], *bias = d.colour[1];
        counts_.skinned_tinted += scale[0] != 0.0f || scale[1] != 0.0f || scale[2] != 0.0f;
        float cut[2][4];
        const bool mirror = mirror_cut(cam, vm[0], vm[1], cut);
        const VertexProgram &lit = skin_programs_[(mirror ? 3 : 0) + (points ? 1 : 0)], &shine = skin_programs_[(mirror ? 3 : 0) + 2];
        fog_ab_[0] = d.fog[2] / 255.0f;
        fog_ab_[1] = d.fog[3] / 255.0f;
        lap(at, 8);
        auto set_uniforms = [&](const VertexProgram &program, const Setup &s) {
            if (!lights_made) {
                make_lights();
            }
            // (the matrix to clip space and the texture's scale are the set-up's)
            float rows[8][4], tex[4] = {s.texture ? s.texture->sx : 0.0f, s.texture ? s.texture->sy : 0.0f, 0.0f, 0.0f};
            clip_rows(vm[0], s, &rows[0]);
            clip_rows(vm[1], s, &rows[4]);
            void *buffer = nullptr;
            checked(sceGxmReserveVertexDefaultUniformBuffer(context_, &buffer), "sceGxmReserveVertexDefaultUniformBuffer");
            tape_1(T_RESERVE_V);
            set(buffer, program.sets, 32, &rows[0][0]);
            set(buffer, program.set_lights, 24, &lights[0][0]);
            for (int i = 0; i < 3; i++) {
                set(buffer, program.c[i], 4, d.light_col[i]);
            }
            set(buffer, program.amb, 4, d.light_col[3]);
            set(buffer, program.tex, 4, tex);
            set(buffer, program.fogab, 4, fog_ab_);
            set(buffer, program.scale, 4, scale);
            set(buffer, program.bias, 4, bias);
            set(buffer, program.sphere, 16, &sphere[0][0]);
            set(buffer, program.pp, 32, pp);
            set(buffer, program.pc, 16, pc);
            set(buffer, program.cut, 8, &cut[0][0]);
            if (arm) {
                tape_move(program, d.camera, s, vm_arm[0], vm_arm[1], false, false, true);
            } else if (widen) {
                tape_move(program, d.camera, s, vm[0], vm[1], false, mirror);
            }
            counts_.vertex_uniforms++;
        };
        // (solid: no scale, and an alpha of the GS's 1 or more)
        if (skin_merge_ && keep_ && cull_ && scale[3] == 0.0f && bias[3] >= 128.0f) {
            PORT_STAGE(ST_MESH);
            SkinList &l = skin_list_of(held);
            lap(at, 9);
            if (l.ok) {
                PORT_STAGE(ST_CULL);
                auto leave = [&]() {
                    bool changed = l.fogcol && front_.put(gs_reg::fogcol, d.fogcol);
                    changed |= put_ops(l.net);
                    if (changed) {
                        state_changed();
                    }
                    vertex_uniforms_ = false;
                    fetched_.clear();
                };
                if (unseen || outside(l.sets, l.box, l.w)) {
                    counts_.meshes_culled += l.meshes.size();
                    counts_.reflection_skipped += unseen ? l.meshes.size() : 0;
                    counts_.mirror_out += cam.mode == 1;
                    if (uint32_t(counts_.scenes) - l.told > 600) { // (it was sent: its box may have made room for another's)
                        tell_box(l);
                    }
                    leave();
                    return;
                }
                // (behind walls: occl_ above. Its box is drawn first, to ask; the model is left out while the box was
                // hidden. Not the reflection's)
                OcclDraw occl;
                if ((d.kind == RD_KIND_ENTITY || d.kind == RD_KIND_MAP_OBJECT) && cam.mode != 1 && !mirror && occl_can()) {
                    occl.want = true;
                    occl.key = occl_key(d);
                    occl.owner = occl_owner(d);
                    if (!l.order.empty()) {
                        const SkinGroup &first = l.groups[l.order[0]];
                        bool changed = l.fogcol && front_.put(gs_reg::fogcol, d.fogcol);
                        changed |= put_ops(first.ops);
                        if (changed) {
                            state_changed();
                        }
                        Setup made;
                        const Setup &s = setup_of(first.kept, front_.prim_in_effect(), made);
                        if (s.draw && occl_box(l.box, l.sets, l.w, vm, s, occl) && occl_hidden(occl.key)) {
                            counts_.occl_skipped++;
                            leave();
                            return;
                        }
                    }
                }
                const VertexProgram *set_for = nullptr;
                float set_place[7] = {};
                if (l.order.empty()) { // (its first time: each set-up made to see which are soft)
                    for (const SkinGroup &group : l.groups) {
                        if ((l.fogcol && front_.put(gs_reg::fogcol, d.fogcol)) | put_ops(group.ops)) {
                            state_changed();
                        }
                        Setup made;
                        group.soft = !group.shine && soft_group(setup_of(group.kept, front_.prim_in_effect(), made));
                    }
                    order_groups(l);
                }
                bool order_stays = true;
                for (const uint8_t which : l.order) {
                    const SkinGroup &group = l.groups[which];
                    PORT_STAGE(ST_REGS);
                    bool changed = l.fogcol && front_.put(gs_reg::fogcol, d.fogcol);
                    changed |= put_ops(group.ops);
                    if (changed) {
                        state_changed();
                    }
                    PORT_STAGE(ST_CULL);
                    if (l.groups.size() > 1 && outside(group.sets, group.box, l.w)) {
                        counts_.skinned_culled++;
                        continue;
                    }
                    const uint32_t prim = front_.prim_in_effect();
                    const VertexProgram &program = group.shine ? shine : lit;
                    Setup made;
                    PORT_STAGE(ST_SETUP);
                    const Setup &s = setup_of(group.kept, prim, made);
                    if (!group.shine && s.draw && group.soft != soft_group(s)) { // (another texture in its place since)
                        group.soft = !group.soft;
                        order_stays = false;
                    }
                    PORT_STAGE(ST_APPLY);
                    if (!s.draw || !apply(s, program, 1)) {
                        continue;
                    }
                    PORT_STAGE(ST_UNIFORMS);
                    const float place[7] = {s.zmax, s.ofx, s.ofy, s.gw, s.gh, s.texture ? s.texture->sx : 0.0f, s.texture ? s.texture->sy : 0.0f};
                    if (!vertex_uniforms_ || set_for != &program || memcmp(place, set_place, sizeof(place)) != 0) {
                        set_uniforms(program, s);
                        set_for = &program;
                        memcpy(set_place, place, sizeof(place));
                        vertex_uniforms_ = true;
                    }
                    PORT_STAGE(ST_DRAW);
                    stream(l.vertices);
                    checked(draw_call(l.indices + group.first_index, group.index_count), "sceGxmDraw (a part of a skinned model)");
                    counts_.runs++;
                    counts_.skin_groups++;
                    counts_.skin_batches += group.batches;
                    counts_.triangles += group.index_count / 3;
                    counts_.skinned_sphere += group.shine;
                    counts_.flat += !group.shine && !bits(prim, 3, 1);
                }
                PORT_STAGE(ST_SKINNED);
                if (!order_stays) {
                    order_groups(l);
                }
                leave();
                return;
            }
        }
        for (uint32_t at_mesh = 0; at_mesh < held.count; at_mesh++) {
            const RdMeshData *mesh = held.meshes[at_mesh];
            if (mesh->format != RD_VF_FLOAT_SKIN) {
                counts_.meshes_refused++;
                continue;
            }
            PORT_STAGE(ST_MESH);
            GpuMesh &g = skin_mesh_of(*mesh);
            lap(at, 9);
            if (!g.ok) {
                continue;
            }
            PORT_STAGE(ST_CULL);
            if (cull_ && g.cullable) {
                if (unseen) {
                    leave_out(g, d);
                    counts_.reflection_skipped++;
                    continue;
                }
                if (outside(g.sets, g.box, g.w)) {
                    leave_out(g, d);
                    lap(at, 11);
                    continue;
                }
            }
            for (const Run &run : g.runs) {
                for (uint32_t pass = 0; pass < 1u + run.sphere; pass++) {
                    PORT_STAGE(ST_REGS);
                    if (keep_) {
                        bool changed = !pass && run.fogcol && front_.put(gs_reg::fogcol, d.fogcol);
                        changed |= put_ops(pass ? run.ops2 : run.ops);
                        if (changed) {
                            state_changed();
                        }
                    } else {
                        const RdBatch &b = mesh->batches[run.batch];
                        if (!pass && run.fogcol) {
                            front_.write(gs_reg::fogcol, d.fogcol);
                        }
                        const RdArray<uint64_t> &ad = pass ? b.ad2 : b.ad;
                        for (size_t i = 0; i + 1 < ad.size(); i += 2) {
                            front_.write(uint32_t(ad[i]), ad[i + 1]);
                        }
                        front_.write(gs_reg::prim, ((pass ? b.tag2[0] : b.tag[0]) >> 47) & 0x7FF);
                    }
                    counts_.ad_writes += pass ? run.ad2_count : run.ad_count;
                    counts_.runs_seen++;
                    if (run.index_count == 0) {
                        counts_.runs_empty++;
                        continue;
                    }
                    uint32_t prim = front_.prim_in_effect();
                    lap(at, 10);
                    PORT_STAGE(ST_CULL);
                    if (cull_ && run.cullable && g.runs.size() > 1) { // (a mesh of one run: the mesh's test was this one)
                        if (outside(run.sets, run.box, run.w)) {
                            counts_.skinned_culled++;
                            lap(at, 11);
                            continue;
                        }
                    }
                    lap(at, 11);
                    const VertexProgram &program = pass ? shine : lit;
                    Setup made;
                    PORT_STAGE(ST_SETUP);
                    const Setup &s = keep_ ? setup_of(pass ? run.kept2 : run.kept, prim, made)
                                           : (make_setup(front_.registers(), prim, true, 0, 0, made), made);
                    PORT_STAGE(ST_APPLY);
                    if (!s.draw || !apply(s, program, 1)) {
                        lap(at, 12);
                        continue;
                    }
                    lap(at, 12);
                    PORT_STAGE(ST_UNIFORMS);
                    set_uniforms(program, s);
                    PORT_STAGE(ST_DRAW);
                    stream(g.vertices);
                    checked(draw_call(g.indices + run.first_index, run.index_count),
                            "sceGxmDraw (a skinned mesh)");
                    counts_.runs++;
                    counts_.triangles += run.index_count / 3;
                    counts_.skinned_sphere += pass;
                    counts_.flat += !pass && !bits(prim, 3, 1);
                    lap(at, 13);
                }
            }
            PORT_STAGE(ST_SKINNED);
        }
        // (the next draw's uniforms are its own)
        vertex_uniforms_ = false;
        fetched_.clear();
    }

    GifFrontEnd front_;
    TextureStore store_;
    SceGxmContext *context_ = nullptr;
    SceGxmRenderTarget *target_ = nullptr;
    SceGxmRenderTarget *targets_[NSIZES] = {}; // (each size's: SIZES)
    int sizes_ = 1;                            // the sizes there are targets for
    // Dynamic resolution (docs/port/VITA.md): the world drawn at a smaller size into world_[0] (a frame's) or
    // world_[1] (a picture between's), scaled up into the frame at the game's mark at the world's end, and the HUD,
    // the menus and the text drawn over it at the whole size. KF4_VITA_SIZE_WHOLE=1, a test: the whole picture drawn
    // smaller and scaled up by the display (no pass of its own, the HUD as soft as the world).
    Screen world_[2];
    bool split_open_ = false;      // a frame's world is being drawn into world_[0], swapped into split_slot_
    int split_slot_ = -1;
    int rest_slot_ = -1;           // the frame whose world was scaled up: its scenes after are the rest's
    // (the rest, the HUD, the menus and the text, flat sprites with no edges of their own to smooth, drawn without
    // multisampling, which is most of its time: the chip loads and resolves four of each pixel. KF4_VITA_REST_MSAA=1,
    // a test: with it, as the world)
    SceGxmRenderTarget *rest_target_ = nullptr;
    SceGxmColorSurface rest_surface_;
    bool mark_seen_ = false;       // the game marked the world's end in the frame being drawn
    bool world_marked_ = false;    // ... in the frame before (the frames of play: not the title, not every menu)
    int tape_world_size_ = 0;      // the size the tape's frame drew its world at (0: the whole)
    bool tape_split_ = false;      // the tape's frame drew its world apart
    bool tape_mirror_ = false;     // and turned it left for right as it was put in
    bool split_mirror_ = false;    // the world being drawn apart is to be turned (mirror_world)
    bool mirror_seen_ = false;     // the game asked for it in the frame being drawn
    Screen *between_into_ = nullptr; // (a picture between's) the buffer the rest is drawn into, at its T_SPLIT
    SceGxmShaderPatcher *patcher_ = nullptr;
    SceGxmDepthStencilSurface depth_, between_depth_;
    Screen screens_[SURFACES];
    std::unordered_map<uint64_t, Bound> surface_bound_;
    int versions_ = 0; // (redrawn) buffers made for a frame's later contents
    uint32_t game_frame_ = 1; // (redrawn) the game's frames whose end was marked, and the vblank of the last
    uint64_t whole_at_ = 0;
    bool surfaces_failed_ = false, snapshot_valid_ = false;
    Counts scene_from_;
    std::unordered_map<const uint32_t *, bool> finer_blocks_; // the finer pictures met: mapped for the chip (finer_mapped)
    std::vector<uint8_t> ripple_adc_;
    std::unordered_map<uint64_t, std::array<float, 6>> ripple_boxes_; // the water's blocks' boxes (draw_ripple)
    std::vector<RipplePlace> ripple_places_;
    uint64_t slow_program_ = 0, slow_mesh_ = 0, slow_meshes_ = 0, slow_batches_ = 0, slow_ad_ = 0;
    float view_w_ = VIEW_W; // the game's frame across the screen
    static constexpr int NOTICE_VBLANKS = 40;
    unsigned int outcomes_ = 0;
    int notice_kind_ = 0, notice_left_ = 0;
    Bound idol_;                               // the loading screen's picture (loading_vblank)
    bool idol_ready_ = false, idol_tried_ = false, idol_drawn_ = false;
    uint8_t *dialog_backdrop_ = nullptr; // (dialog_vblank: the picture under a system dialog)
    bool dialog_open_ = false;
    uint64_t last_heap_reset_ = 0; // (heap_valve)
    void *dialog_depth_ = nullptr;
    uint64_t last_vsync_us_ = 0, last_loading_us_ = 0;
    int edges_ = 0; // the brightness of the lines down the picture's sides, 0 to 128 (none)
    uint8_t bar_colour_[4] = {0, 0, 0, 255};
    // the counts on the screen (hud_sample)
    bool hud_ = false, hud_started_ = false;
    uint8_t *hud_vertices_[HUD_BUFFERS] = {};
    std::vector<uint8_t> hud_text_;
    size_t hud_longest_ = 30;
    uint32_t hud_buffer_ = 0, hud_count_ = 0, hud_frames_ = 0, hud_moves_ = 0;
    bool rec_started_ = false;
    struct {
        uint64_t start = 0, at = 0, draws = 0, triangles = 0, uploads = 0, upload_bytes = 0, resets = 0, between = 0;
        uint32_t idle = 0, dma = 0;
        double disc = 0;
    } rec_; // (the performance recording's counts at the vblank before)
    HudAt hud_before_;
public:
    bool hud_hide_ = false; // a picture of the screen is about to be written
private:
    uint32_t *vis_base_ = nullptr;
    Vis vis_[SCREENS];
    std::vector<WaterBatch> water_batches_;
    bool vis_on_ = true, vis_scene_ = false, water_now_ = false;
    bool water_moves_ = false; // (the water being drawn is moved for the picture between: water_move)
    double water_at_[16] = {}, water_far_ = 0.0, water_nearer_ = 0.5;
    std::vector<uint8_t> water_corners_; // its corners not drawn yet, as they are in the primitives' memory
    int vis_set_ = -1;
    uint64_t vis_tested_ = 0, vis_passed_ = 0, vis_polled_ = ~0ull;
    uint64_t water_seen_ = 0; // the last frame (of those shown) with some of the reflection's water on the screen
    RdCamera mirror_cam_ = {}; // the world's camera of the frame that last drew the reflection's buffer
    bool mirror_new_ = false, mirror_cam_ok_ = false;
    uint64_t water_near_ = 0; // the last with a block of it in view and points past the GS's range (draw_ripple)
    const bool skip_reflection_ = !getenv("KF4_VITA_GS_REFLECTION") || atoi(getenv("KF4_VITA_GS_REFLECTION")) == 0;
    Arena hold_; // the vertices of the batches kept (plain memory)
    std::vector<Held> held_;
    bool prim_held_ = false, ending_ = false;
    int snapshot_of_ = -1;
    uint64_t arena_serial_ = 0;
    int open_ = -1, shown_ = 0;
    int frame_last_ = -1, frame_before_ = -1; // the screen last drawn into, and the other one before it (edges)
    const bool solid_ = !getenv("KF4_VITA_SOLID") || atoi(getenv("KF4_VITA_SOLID")) != 0; // (solid_of)
    // (pictures between: the comment at T_VERTEX)
    bool leaving_ = false; // (show_swapped)
    void screen_waited(uint64_t us) {
        waited_us_ += uint32_t(us);
        waited_all_ += uint32_t(us);
        __atomic_fetch_add(&port_vita_screen_waited_us, uint32_t(us), __ATOMIC_RELAXED);
    }
    uint32_t waited_us_ = 0; // (this thread's waits for the chip and the screen: the performance recording)
    bool rec_early_ = false; // (a frame shown by show_swapped since the last vblank: the performance recording)
    bool between_on_ = false;
    uint64_t tex0_seen_[2] = {~uint64_t(0), ~uint64_t(0)};
    uint32_t movie_number_ = ~0u; // (movie_over: the replacement's picture last drawn, and where)
    int movie_slot_ = -1;
    bool movie_in_scene_ = false;
    // 4x (or 2x) multisampling of the screens' scenes (KF4_VITA_MSAA=0|2 for none or 2x): their render target takes that
    // many samples a pixel, which their colour is resolved from as a scene ends, and the frames' depth buffers keep
    // them all; the other buffers the game draws into stay at one
    SceGxmMultisampleMode msaa_ = SCE_GXM_MULTISAMPLE_NONE;
    bool ms_for(int screen) const { return msaa_ != SCE_GXM_MULTISAMPLE_NONE && screen >= 0 && screen <= SNAPSHOT && !screens_[screen].target && !(screen == rest_slot_ && rest_target_); } // (the open scene has one: no bars beside the 4:3 frame) // (texture_written: TEX0 last written, but its CLD)
    int prim_arenas_ = 3;
    Screen between_[2], spare_;       // the buffers the pictures between are drawn into, in turn; the game's frames' spare
    SceGxmSyncObject *flip_sync_[2] = {nullptr, nullptr};
    uint32_t flips_ = 0;
    int on_display_phys_ = 0;         // the buffer last queued for the screen (on_screen's index)
    int between_ready_ = -1;          // the picture (between_'s index) drawn at the last vblank, to be shown at this one
    int between_last_ = 0;
    uint64_t between_frames_ = 0, between_off_until_ = 0, between_behind_from_ = 0; // (in moving frames)
    uint32_t between_still_ = 0; // frames in a row that wanted no picture between (flips_held)
    uint64_t pace_last_ = 0, pace_sum_ = 0, slow_until_ = 0, slow_rest_ = pace_by_room() ? 30 : 120;
    // (the pace by the threads' own times: pace_frame)
    struct PaceFrame {
        uint32_t dma, game, us, vblanks; // the work, a picture between with it; the game's thread's; how long it was
    };
    static constexpr uint32_t PACE_FRAMES = 12;
    static constexpr uint64_t REST_OPEN = ~uint64_t(0) >> 1; // (slow_until_: until there is room)
    PaceFrame pace_frames_[PACE_FRAMES] = {};
    uint32_t pace_frame_ = 0, pace_vblanks_since_ = 0, pace_dma_ = 0, pace_idle_ = 0;
    uint64_t pace_from_ = 0, rest_least_ = 0, rest_began_ = 0;
    uint32_t waited_all_ = 0, pace_waited_ = 0, pace_waited_from_ = 0; // (as waited_us_, never begun again)
    uint32_t between_us_ = 0; // the last picture between's time on this thread; 0: none since the last frame shown
    float between_share_ = 0.09f; // ... as a part of its frame's (0.09: the mean of the recordings)
    int late_score_ = 0;
    bool rest_ends_ = false;
    uint32_t slow_tried_ = 0;
    bool pace_was_active_ = true, pace_was_slow_ = false;
    bool tape_live_ = false;          // the frame's draws are kept (said at its first scene)
    uint32_t pace_count_ = 0;
    uint32_t between_behind_count_ = 0;
    uint32_t between_serial_ = 0;     // the last picture's, which the chip writes at BETWEEN_NOTIFY when it is drawn
    bool between_reads_[PRIM_ARENAS] = {}; // the primitives' memories the last pictures read
    uint32_t between_read_serial_[PRIM_ARENAS] = {}; // ... and the last picture that read each
    uint32_t arena_gen_[PRIM_ARENAS] = {}; // how many times each was started again
    std::vector<uint32_t> tape_;      // the frame's
    std::vector<std::pair<int, uint32_t>> tape_arenas_; // the primitives' memories it reads, each with its arena_gen_
    int tape_slot_ = -1;              // the screen's buffer the frame is drawn into
    bool tape_open_ = false;          // the scene that is open is that buffer's: what the chip is told is kept
    bool tape_done_ = true;           // the frame is over (its picture drawn or not): the next scene starts another
    bool tape_bad_ = false;           // something in the frame the tape cannot draw again
    uint32_t tape_pause_ = 0;         // (bits) draws of the frame alone: 1 the questions to the chip, 2 the near cut's pieces
    uint32_t tape_moves_ = 0, tape_serial_ = 0xFFFFFFFFu;
    std::vector<TapeCamera> tape_cams_, prev_cams_; // this frame's cameras by index, and the frame before's
    uint32_t cams_serial_ = 0xFFFFFFFFu, cams_moving_ = 0;
    bool prev_cams_ok_ = false, cams_cut_ = false;
    uint64_t clock_ = 0, scene_serial_ = 0;
    ChipStore meshes_arena_, meshes_more_, textures_arena_;
    Arena pictures_, prims_[PRIM_ARENAS];
    uint8_t *prims_base_[PRIM_ARENAS] = {}; // (take_prims: the first block of each, the blocks added, and those in use)
    std::vector<uint8_t *> prims_more_[PRIM_ARENAS];
    size_t prims_at_[PRIM_ARENAS] = {};
    uint32_t reset_waits_ = 0;
    int prim_arena_ = 0;
    volatile unsigned int *notify_ = nullptr;
    uint32_t notify_want_[PRIM_ARENAS] = {};
    uint16_t *prim_indices_ = nullptr;
    VertexProgram mesh_programs_[10], skin_programs_[6], prim_program_, menu_program_, effect_program_; // (the second halves: with the mirror's cut)
    EffectGroup effect_groups_[EFFECT_GROUPS];
    uint32_t effect_groups_used_ = 0, effects_waiting_ = 0 /* vertices */, effects_camera_ = 0;
    float effects_ws_[16] = {};
    bool effects_move_ = false, effects_together_ = false, in_effect_ = false;
    bool cut_ok_ = true;
    RdCamera cut_camera_;
    float cut_plane_[4] = {};
    bool cut_known_ = false, cut_on_ = false;
    // (KF4_VITA_GS_CULL=0: every run drawn, in view or not)
    const bool cull_ = !getenv("KF4_VITA_GS_CULL") || atoi(getenv("KF4_VITA_GS_CULL")) != 0;
    std::unordered_map<uint32_t, FragmentShader> fragment_shaders_;
    std::unordered_map<uint64_t, FragmentProgram> fragment_programs_;
    std::unordered_map<RdMesh, GpuMesh> meshes_;
    struct Later {
        const void *at;
        uint32_t bytes, scene;
    };
    std::deque<Later> later_; // (memory to be given back when the chip is sure to be done with it)
    uint32_t going_step_ = 0, going_age_ = 0, going_was_ = 0, models_looked_ = 0, textures_looked_ = 0; // (models_going)
    Ages going_ages_;
    std::vector<uint64_t> going_;
    Recent<FragmentProgram, 64> programs_recent_;
    Recent<GpuMesh, 4096> meshes_recent_;
    Recent<Bound, 512> bound_recent_;
    // (the kept set-ups, each in one of the two places its registers name; and the runs' lists of writes)
    static constexpr uint32_t KEPT = 1024;
    std::vector<Kept> kept_ = std::vector<Kept>(KEPT);
    uint32_t bound_serial_ = 0; // (bound_ emptied: the kept set-ups' textures are gone)
    OpPool op_pool_;
    // (the draws' kept lists of meshes, each in one of the two places its meshes' addresses name; FOGCOL_OF_DRAW: a
    // value no FOGCOL has, its top bits set, for the draw's own while a list's net writes are made)
    static constexpr uint32_t LISTS = 1024;
    static constexpr uint64_t FOGCOL_OF_DRAW = ~uint64_t(0);
    std::vector<DrawList> lists_ = std::vector<DrawList>(LISTS);
    DrawList scratch_list_;
    std::unordered_map<uint64_t, Merged> merged_;
    bool ahead_only_ = false; // (textures_ahead: no texture made that is not straight from its uploads)
    std::deque<Ahead> ahead_; // (named and still to make: ahead_some)
    int ahead_starved_ = 0; // (the vblanks since one was made)
    uint64_t vsync_began_us_ = 0;
    std::vector<SkinList> skin_lists_ = std::vector<SkinList>(LISTS);
    std::unordered_map<uint32_t, MenuGpu> menu_meshes_; // (by PortMenuMesh::id)
    const bool skin_merge_ = !getenv("KF4_VITA_SKIN_MERGE") || atoi(getenv("KF4_VITA_SKIN_MERGE")) != 0;
    const bool merge_ = !(getenv("KF4_VITA_GS_MERGE") && atoi(getenv("KF4_VITA_GS_MERGE")) == 0);
    uint64_t merges_scene_ = 0;
    uint32_t merges_ = 0; // (in that scene)
    uint32_t list_sweeps_ = 0;
    GpuMesh no_mesh_; // (what mesh_of gives when there is no memory for a mesh: not ok)
    // (KF4_VITA_GS_KEEP=0: every run's registers written one by one and its set-up made from them each time. Not
    // with KF4_VITA_GS_FORCE, which changes a set-up after its texture is found)
    const bool keep_ = !(getenv("KF4_VITA_GS_KEEP") && atoi(getenv("KF4_VITA_GS_KEEP")) == 0) && !getenv("KF4_VITA_GS_FORCE");
    std::unordered_map<uint64_t, Texels> texels_;
    std::unordered_map<uint64_t, KeptPalette> palettes_;
    std::unordered_map<uint64_t, Bound> bound_;
    bool clut_pending_ = false; // a CLUT load owed (texture_written)
    uint64_t clut_tex0_ = 0, clut_texclut_ = 0, clut_sig_ = 0, clut_id_ = 0, clut_serial_ = 0;
    uint32_t cbp_[2] = {0xFFFFFFFFu, 0xFFFFFFFFu}; // CBP0 and CBP1 (texture_written)
    // (texture_written: the last load named, what it read of TEX0 and TEXCLUT, the blocks' epoch then, and its name)
    uint64_t clut_reads_ = 0, clut_reads_texclut_ = 0, clut_reads_epoch_ = 0, clut_reads_id_ = 0;
    // Which upload or copy wrote each block of the GS's memory last, and those the store has not been given.
    // (KF4_VITA_BY_PLACE=0: each upload written into the tables by block, as until 2026-12-23)
    const bool by_place_ = !(getenv("KF4_VITA_BY_PLACE") && atoi(getenv("KF4_VITA_BY_PLACE")) == 0);
    // (KF4_VITA_STRAIGHT=0: every texture and palette read by the store, as until 2026-12-24: texels_straight)
    const bool straight_ = by_place_ && !(getenv("KF4_VITA_STRAIGHT") && atoi(getenv("KF4_VITA_STRAIGHT")) == 0);
    BlockOwners owners_{store_, [](uint32_t block) { return process_known_blocks().find(block); }, by_place_, straight_};
    BlockUploads texels_from_; // (the uploads a texture or a palette is read straight from: filled at each)
    StraightTexels straight_texels_;
    bool blocks_forgotten_ = false; // (since the last frame's end)
    // the bytes of the large uploads of no known block sent last, by their hash (uploaded)
    static constexpr size_t RECENT_BYTES = 4u * 1024u * 1024u;
    std::unordered_map<uint64_t, std::shared_ptr<const std::vector<uint8_t>>> recent_;
    size_t recent_bytes_ = 0;
    std::vector<uint8_t> strip_made_; // (strip_vertices)
    std::unordered_map<uint64_t, Bound> by_content_; // textures by what their blocks hold (bind)
    bool reset_wanted_ = false;
    std::vector<std::shared_ptr<const RdMeshData>> fetched_;
    std::vector<int32_t> mesh_words_; // (RdVertices::all: one mesh's at a time)
    std::vector<uint8_t> fifo_;
    size_t fifo_at_ = 0;
    // (the batch of primitives being gathered: its state, and its vertices in the scene's memory)
    bool prim_state_ = false;
    uint32_t prim_bits_ = 0, prim_cols_ = 0, prim_rows_ = 0, prim_count_ = 0;
    Setup prim_setup_;
    uint8_t *prim_first_ = nullptr;
    // (what the scene has set)
    const SceGxmVertexProgram *last_vertex_ = nullptr;
    const SceGxmFragmentProgram *last_fragment_ = nullptr;
    float lines_ = GS_H; // the lines of the game's frame
    uint32_t smode2_seen_ = 0xFFFFFFFFu; // (the display's SMODE2 at the last vblank: vsync)
    const bool steady_fields_ = !(getenv("KF4_VITA_GS_FIELDS") && atoi(getenv("KF4_VITA_GS_FIELDS")) != 0);
    uint64_t pace_vblanks_ = 0, pace_at_ = 0;
    int frame_slot_ = -1;   // (the screen buffer a scene was last begun in: the frame being drawn)
    bool reopened_ = false; // (the scene open is one more of its frame's)
    bool tear_on_ = false; // (TearWatch)
    uint64_t tear_flip_sum_ = 0, tear_flips_ = 0; // (how long after the screen's vblank the buffers were queued)
    uint64_t log_scene_ = getenv("KF4_VITA_GS_LOG2") ? strtoull(getenv("KF4_VITA_GS_LOG2"), nullptr, 0) : 0;
    int log_lines_ = 0;
    uint64_t times_every_ = getenv("KF4_VITA_GS_TIMES") ? strtoull(getenv("KF4_VITA_GS_TIMES"), nullptr, 0) : 0;
    bool timed_ = times_every_ != 0; // (or --stats: vita_gs_timed)
    uint64_t parts_us_[16] = {};
    uint64_t feed_us_[4] = {}, feed_calls_[4] = {}, feed_bytes_[4] = {}, feed_longest_ = 0;
    size_t feed_longest_bytes_ = 0;
    int feed_longest_path_ = 0;
    bool feed_printed_ = false;
    uint8_t feed_longest_copy_[512] = {};
    uint64_t feed_parts_[4] = {}, feed_longest_parts_[4] = {};
    Counts before_;
    SceGxmTexture last_texture_;
    bool texture_set_ = false;
    const void *last_stream_ = nullptr;
    uint32_t last_z_ = 0xFFFFFFFFu;
    uint8_t last_stencil_ = 0xFF;
    bool date_run_ = false; // the last draw tested the frame's alpha (the stencil)
    const bool log_targets_ = getenv("KF4_VITA_GS_LOG_TARGETS") != nullptr;
    std::unordered_set<uint64_t> noted_;
    uint64_t vblanks_ = 0;
    PassStream pass_stream_;
    uint32_t pass_ = 0;      // the screen pass whose packets are being read (draw_pass), 0 none
    bool pass_skip_ = false; // ... and its sprites change nothing
    bool self_last_ = false; // (add_primitive: the last primitive was a frame times a colour)
    bool fragment_uniforms_ = false, vertex_uniforms_ = false;
    float last_alpha_[4] = {}, last_fogcol_[4] = {}, fog_ab_[4] = {}, last_fog_ab_[4] = {};
    Counts counts_;
};

Renderer *renderer;

} // namespace

extern "C" int vita_gs_open(void) {
    renderer = new Renderer();
    if (!renderer->open()) {
        renderer = nullptr; // (left as it is: GXM's own state is not taken down)
        return 0;
    }
    return 1;
}

extern "C" void vita_gs_timed(int timed) {
    renderer->timed(timed != 0);
}

extern "C" void vita_gs_close(void) {
    if (renderer) {
        renderer->close();
    }
}

extern "C" void vita_gs_gif(int path, const void *data, size_t bytes) {
    renderer->feed(path, data, bytes);
}

extern "C" void vita_gs_gif_image_known(int path, const uint64_t *values, size_t count, uint32_t qwords) {
    renderer->image_known(path, values, count, qwords);
}

extern "C" void vita_gs_registers(const uint64_t *packet, size_t count) {
    renderer->registers(packet, count);
}

extern "C" void vita_gs_read_fifo(void *dst, uint32_t qwords) {
    renderer->read_fifo(dst, qwords);
}

extern "C" void vita_gs_vsync(const uint64_t *privileged, uint64_t vblank) {
    (void)vblank;
    renderer->vsync(privileged);
}

extern "C" void vita_gs_dialog(int up) {
    dialog_wanted.store(up != 0, std::memory_order_release);
}

extern "C" void vita_gs_print_ahead(void) {
    if (renderer) {
        renderer->print_ahead(stderr);
    }
}

extern "C" void vita_gs_idle(void) {
    renderer->idle();
}

extern "C" void vita_gs_flow_note(const char *what, int a) {
    flow.note(what, a);
}

extern "C" int vita_gs_ahead_idle(void) {
    return renderer->ahead_idle();
}

extern "C" unsigned int vita_gs_ahead_waiting(void) {
    return ahead_waiting_us.load(std::memory_order_relaxed);
}

extern "C" void vita_gs_hud_hide(int hide) {
    // (KF4_VITA_HUD=2: in the pictures written too, to see them as the screen has them)
    static const bool always = getenv("KF4_VITA_HUD") && atoi(getenv("KF4_VITA_HUD")) == 2;
    renderer->hud_hide_ = hide != 0 && !always;
}

extern "C" void vita_gs_read_screen(uint32_t *rgba) {
    renderer->read_screen(rgba);
}

extern "C" int vita_gs_water_unseen(void) {
    return water_unseen_now.load(std::memory_order_relaxed);
}

extern "C" int vita_gs_menu_models(void) {
    return menu_models_drawn.load(std::memory_order_relaxed);
}

extern "C" int vita_gs_native_kinds(void) {
    // (every kind the game can hand over: VU1 emulates none of them. Programs other than 0x000 and 0x280 are not drawn yet)
    return PORT_ND_ACCEPTED;
}

extern "C" void vita_gs_print_stats(FILE *out) {
    if (renderer) {
        renderer->print(out);
    }
}
