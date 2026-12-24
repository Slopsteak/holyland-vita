// The renderer core of native draw (port/include/port/render.h): meshes parsed from PS2 data blocks and
// cached, and the per-frame side buffer of draws.
#if defined(__arm__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <type_traits>
#include <unordered_map>

#include "render_internal.hpp"

#include <unordered_set>

extern "C" {
#include "port/gs_capture_format.h"
#include "port/stage.h"
}

RdStats rd_stats;
__attribute__((weak)) int rd_heap_tight; // (in port/gs/shared/known_uploads.cpp too, for what links one)

namespace {

// ---- Parsing a block ----------------------------------------------------------------------------
// A block is a stream of VIF codes, as VIF1 reads it (port/platform/vif1.c is the model): UNPACKs into
// VU1 memory relative to TOPS (FLG), and MSCAL/MSCNT, each a VU1 run of the batch at TOP. VU1 memory
// is modelled as far as the batches need it: two buffers for TOPS to alternate between, and which of
// their qwords this block has written. A batch whose tag, vertices or A+D packet the block did not
// write itself (left by the packets before it on the PS2) is not something the block alone describes:
// the block is refused.
const uint32_t VU_QWORDS = 1024;
const uint32_t BUFFER_A = 0x080, BUFFER_B = 0x240; // (the game's own TOPs: Packet_LayOutBuffers' BASE/OFFSET)
const uint32_t N_MAX = 39;                         // vu1_hle.c: more and the vertices reach TOP+0xA0

const char *why_refused = "";

struct VuModel {
    uint32_t mem[VU_QWORDS][4];
    uint8_t written[VU_QWORDS]; // by the block, since its last run
    uint8_t ever[VU_QWORDS];    // by the block, in any of its runs (program 0x700's vertex n: RdBatch::past)
};

uint32_t unpack_bits(uint32_t cmd) {
    uint32_t vn = (cmd >> 2) & 3, vl = cmd & 3;
    return vl == 3 ? 16 : (vn + 1) * (32u >> vl);
}

uint32_t element(const uint8_t *bytes, uint32_t index, uint32_t vl, bool usn) {
    switch (vl) {
    case 0: {
        uint32_t v;
        memcpy(&v, bytes + index * 4, 4);
        return v;
    }
    case 1: {
        uint16_t v;
        memcpy(&v, bytes + index * 2, 2);
        return usn ? v : uint32_t(int32_t(int16_t(v)));
    }
    default: {
        uint8_t v = bytes[index];
        return usn ? v : uint32_t(int32_t(int8_t(v)));
    }
    }
}

// The batch at top (a VU1 run of program 0x000's shape: vu1_hle.c), into mesh. silhouette: a run of program
// 0x5A0 instead (RD_VF_SILHOUETTE; port/platform/vu1_hle_5a0.c is its specification), on the same blocks: it
// is 0x000's transform, projection, clipping, ADC and ST by q, but it kicks no A+D packet (the batch has
// none), its colour is 0 (no lights: RGBAQ 0), its fog 0 (clamped to 0..0), and ST's z is 1.0 for every
// vertex but the last two, which keep the data's. So the batch is stored as program 0x000 would draw it to
// give the same: each vertex's colour qword 0 and its ST's z 4096 (ITOF12: exactly 1.0) but the last two's;
// the draw's record has no lights and no fog, and the program 0x000 shader draws it.
// What the parser has found of a block, before it is a mesh's (the game's thread only): the batches' arrays are numbers
// of places in ads and triangles until finish
struct MeshMaking {
    std::vector<RdBatch> batches;
    std::vector<int32_t> vertices;
    std::vector<uint64_t> ads;
    std::vector<uint8_t> triangles;
    struct Places {
        uint32_t ad, ad2, triangles;
    };
    std::vector<Places> places;
    void begin() {
        batches.clear();
        vertices.clear();
        ads.clear();
        triangles.clear();
        places.clear();
    }
    // the writes from `from` on, a batch's: those of the last batch when they are the same
    uint32_t same_ads(uint32_t from, uint32_t before, uint32_t before_count) {
        const uint32_t count = uint32_t(ads.size()) - from;
        if (count == before_count && std::equal(ads.begin() + from, ads.end(), ads.begin() + before)) {
            ads.resize(from);
            return before;
        }
        return from;
    }
    void take(RdBatch &b, uint32_t ad, uint32_t ad2, uint32_t first_triangle) {
        b.triangles.n = uint32_t(triangles.size()) - first_triangle;
        places.push_back({ad, ad2, first_triangle});
        batches.push_back(b);
    }
    // All of it into one piece of the mesh's
    void finish(RdMeshData &mesh) const {
        const bool narrow = std::all_of(vertices.begin(), vertices.end(), [](int32_t v) { return v == int16_t(v); });
        const size_t batch_words = (batches.size() * sizeof(RdBatch) + 7) / 8;
        const size_t vertex_words = (vertices.size() * (narrow ? 2 : 4) + 7) / 8;
        const size_t words = batch_words + ads.size() + vertex_words + (triangles.size() + 7) / 8;
        static_assert(std::is_trivially_copyable<RdBatch>::value && alignof(RdBatch) <= 8, "a batch is copied by its bytes");
        mesh.store.reset(new uint64_t[words]);
        mesh.store_bytes = uint32_t(words * 8);
        RdBatch *const b = reinterpret_cast<RdBatch *>(mesh.store.get());
        uint64_t *const ad = mesh.store.get() + batch_words;
        uint64_t *const v = ad + ads.size();
        uint8_t *const t = reinterpret_cast<uint8_t *>(v + vertex_words);
        memcpy(static_cast<void *>(b), batches.data(), batches.size() * sizeof(RdBatch));
        memcpy(ad, ads.data(), ads.size() * 8);
        memcpy(t, triangles.data(), triangles.size());
        for (size_t i = 0; i < batches.size(); i++) {
            b[i].ad.at = ad + places[i].ad;
            b[i].ad2.at = ad + places[i].ad2;
            b[i].triangles.at = t + places[i].triangles;
        }
        mesh.batches = {b, uint32_t(batches.size())};
        mesh.vertices = RdVertices();
        mesh.vertices.n = uint32_t(vertices.size());
        if (narrow) {
            int16_t *out = reinterpret_cast<int16_t *>(v);
            for (size_t i = 0; i < vertices.size(); i++) {
                out[i] = int16_t(vertices[i]);
            }
            mesh.vertices.narrow = out;
        } else {
            memcpy(v, vertices.data(), vertices.size() * 4);
            mesh.vertices.wide = reinterpret_cast<const int32_t *>(v);
        }
    }
};
MeshMaking making;

bool take_batch(const VuModel &vu, uint32_t top, uint32_t start, bool silhouette = false) {
    if (silhouette && start != RD_PROGRAM_CONTINUE && start != 0x5A0) {
        why_refused = "an MSCAL of another program in a 0x5A0 block";
        return false;
    }
    if (!vu.written[top]) {
        why_refused = "a batch's GIF tag is not the block's";
        return false;
    }
    RdBatch b;
    memcpy(b.tag, vu.mem[top], 16);
    uint32_t n = uint32_t(b.tag[0] & 0x7FFF);
    uint32_t nreg = uint32_t(b.tag[0] >> 60), flg = uint32_t((b.tag[0] >> 58) & 3);
    if (n < 3 || n > N_MAX) {
        why_refused = "a batch of fewer than 3 or more than 39 vertices";
        return false;
    }
    if (flg != 0 || nreg != 3 || (b.tag[1] & 0xFFF) != 0x412) {
        why_refused = "a batch whose GIF tag is not ST, RGBAQ, XYZF2";
        return false;
    }
    if (uint16_t(b.tag[1] >> 32) != 0) {
        why_refused = "a batch tag with w set (vu1_hle.c's ADC for every vertex)";
        return false;
    }
    for (uint32_t q = top + 1; q < top + 1 + 4 * n; q++) {
        if (!vu.written[q % VU_QWORDS]) {
            why_refused = "a batch's vertices are not all the block's";
            return false;
        }
    }
    // the A+D packet at TOP+0xA0: a GIF tag (PACKED, A+D) and its writes (program 0x5A0 kicks none)
    uint32_t ad = top + 0xA0;
    if (silhouette) {
        // (none)
    } else if (!vu.written[ad % VU_QWORDS]) {
        why_refused = "a batch's A+D packet is not the block's";
        return false;
    }
    uint64_t adtag[2] = {0, 0};
    if (!silhouette) {
        memcpy(adtag, vu.mem[ad % VU_QWORDS], 16);
    }
    uint32_t ad_n = uint32_t(adtag[0] & 0x7FFF), ad_nreg = uint32_t(adtag[0] >> 60);
    if (!silhouette && (((adtag[0] >> 58) & 3) != 0 || ad_nreg != 1 || (adtag[1] & 0xF) != 0xE || ad_n > 16)) {
        why_refused = "a batch's A+D packet is not A+D";
        return false;
    }
    const uint32_t ad_from = uint32_t(making.ads.size()), first_triangle = uint32_t(making.triangles.size());
    for (uint32_t i = 0; i < ad_n; i++) {
        uint32_t q = (ad + 1 + i) % VU_QWORDS;
        if (!vu.written[q]) {
            why_refused = "a batch's A+D writes are not all the block's";
            return false;
        }
        uint64_t w[2];
        memcpy(w, vu.mem[q], 16);
        making.ads.push_back(w[1] & 0xFF);
        making.ads.push_back(w[0]);
    }
    b.ad.n = ad_n * 2;
    const uint32_t ad_at = making.batches.empty() ? ad_from : making.same_ads(ad_from, making.places.back().ad, making.batches.back().ad.n);
    b.start = start;
    b.first = uint32_t(making.vertices.size() / 16);
    b.count = n;
    {
        uint32_t past = (top + 1 + 4 * n) % VU_QWORDS;
        b.past_known = vu.ever[past] != 0;
        memcpy(b.past, vu.mem[past], 16);
    }
    b.alpha_lo = 255;
    b.alpha_hi = 0;
    for (uint32_t k = 0; k < n; k++) {
        for (uint32_t q = 0; q < 4; q++) {
            const uint32_t *src = vu.mem[(top + 1 + 4 * k + q) % VU_QWORDS];
            for (int f = 0; f < 4; f++) {
                making.vertices.push_back(int32_t(src[f]));
            }
        }
        if (silhouette) {
            int32_t *v = &making.vertices[making.vertices.size() - 16];
            if (k + 2 < n) {
                v[10] = 4096; // (ST's z 1.0)
            }
            v[12] = v[13] = v[14] = v[15] = 0; // (the colour: 0)
        }
        // (the colour's alpha as VU1 leaves it: min(1 * a, 255), FTOI0)
        int32_t a = silhouette ? 0 : int32_t(vu.mem[(top + 4 + 4 * k) % VU_QWORDS][3]);
        uint32_t ac = a < 0 ? 0u : a > 255 ? 255u : uint32_t(a);
        b.alpha_lo = std::min(b.alpha_lo, ac);
        b.alpha_hi = std::max(b.alpha_hi, ac);
    }
    // The triangles, as the GS queues the kicks (the GIF front end, port/gs/shared/pcr_gif.cpp): a kick whose XYZF2 has ADC set
    // by the data (the normal's w, ORed into it by the program) draws nothing. Clipping's ADC is the
    // frame's.
    uint32_t prim = uint32_t((b.tag[0] >> 47) & 0x7FF);
    if (!((b.tag[0] >> 46) & 1)) {
        why_refused = "a batch tag without PRE";
        return false;
    }
    uint32_t type = prim & 7;
    for (uint32_t k = 0; k < n; k++) {
        uint16_t nw = uint16_t(vu.mem[(top + 2 + 4 * k) % VU_QWORDS][3]);
        bool adc = (nw & 0x8000) != 0;
        int a = -1, bb = -1;
        if (type == 3 && k % 3 == 2) {
            a = int(k) - 2;
            bb = int(k) - 1;
        } else if (type == 4 && k >= 2) {
            a = int(k) - 2;
            bb = int(k) - 1;
        } else if (type == 5 && k >= 2) {
            a = 0;
            bb = int(k) - 1;
        } else if (type != 3 && type != 4 && type != 5) {
            why_refused = "a batch of points, lines or sprites";
            return false;
        }
        if (a >= 0 && !adc) {
            making.triangles.push_back(uint8_t(a));
            making.triangles.push_back(uint8_t(bb));
            making.triangles.push_back(uint8_t(k));
        }
    }
    making.take(b, ad_at, ad_at, first_triangle);
    return true;
}

// ---- Program 0x280's batches (RD_VF_FLOAT_SKIN: the skinned models) ------------------------------
// One VU1 run of program 0x280 (port/platform/vu1_hle_280.c is its specification) at top: TOP+0 the
// strip's GIF tag, TOP+1 the second pass's, TOP+2+4k vertex k (position, normal, ST, colour: floats;
// the normal's w ORed into XYZF2's w, but the last vertex's; ST's w the matrix set), TOP+0xA0 the A+D
// packet kicked before the strip, and the second (sphere-mapped) pass when TOP+0xA4.z's low 16 bits
// are not 0: then the A+D packet at TOP+0xA3 and a strip of the same XYZF2s under the tag at TOP+1.
const uint32_t N_MAX_STRIP = 64; // (the trail: WeaponTrail_Push keeps 64 points at most; a triangle's numbers are bytes)
const uint32_t N_MAX_280 = 36; // (vu1_hle_280.c: the HLE leaves more to the interpreter; none in the game)

// a GIF tag of a strip of n vertices of ST, RGBAQ, XYZF2 with PRE; why not, or nullptr
const char *strip_tag_280(const uint64_t tag[2], uint32_t n) {
    uint32_t nreg = uint32_t(tag[0] >> 60), flg = uint32_t((tag[0] >> 58) & 3);
    if (uint32_t(tag[0] & 0x7FFF) != n) {
        return "a 0x280 batch whose second pass's tag has another NLOOP";
    }
    if (flg != 0 || nreg != 3 || (tag[1] & 0xFFF) != 0x412) {
        return "a 0x280 batch whose GIF tag is not ST, RGBAQ, XYZF2";
    }
    if (!((tag[0] >> 46) & 1)) {
        return "a 0x280 batch tag without PRE";
    }
    uint32_t type = uint32_t(tag[0] >> 47) & 7;
    if (type != 3 && type != 4 && type != 5) {
        return "a 0x280 batch of points, lines or sprites";
    }
    return nullptr;
}

// the A+D packet at address (a GIF tag, PACKED A+D, and its writes) into making, their number
// in ad and their place in at; why not, or nullptr
const char *ad_packet_280(const VuModel &vu, uint32_t address, RdArray<uint64_t> &ad, uint32_t &at) {
    if (!vu.written[address % VU_QWORDS]) {
        return "a 0x280 batch's A+D packet is not the block's";
    }
    uint64_t tag[2];
    memcpy(tag, vu.mem[address % VU_QWORDS], 16);
    uint32_t n = uint32_t(tag[0] & 0x7FFF);
    if (((tag[0] >> 58) & 3) != 0 || (tag[0] >> 60) != 1 || (tag[1] & 0xF) != 0xE || n > 16) {
        return "a 0x280 batch's A+D packet is not A+D";
    }
    at = uint32_t(making.ads.size());
    for (uint32_t i = 0; i < n; i++) {
        uint32_t q = (address + 1 + i) % VU_QWORDS;
        if (!vu.written[q]) {
            return "a 0x280 batch's A+D writes are not all the block's";
        }
        uint64_t w[2];
        memcpy(w, vu.mem[q], 16);
        making.ads.push_back(w[1] & 0xFF);
        making.ads.push_back(w[0]);
    }
    ad.n = n * 2;
    return nullptr;
}

// The batch at top (a VU1 run of program 0x280), into mesh: its vertices eight qwords each, the four VU1
// memory has, then (k, its set for the point lights, what its XYZF2's w is ORed with, n) and three
// qwords of 0. (The point lights take vertex 0's set from the tag's w: vu1_hle_280.c, light_set.)
bool take_batch_280(const VuModel &vu, uint32_t top, uint32_t start) {
    if (start != RD_PROGRAM_CONTINUE && start != 0x280) {
        why_refused = "an MSCAL of another program in a 0x280 block";
        return false;
    }
    if (!vu.written[top] || !vu.written[(top + 1) % VU_QWORDS]) {
        why_refused = "a 0x280 batch's GIF tags are not the block's";
        return false;
    }
    RdBatch b;
    memcpy(b.tag, vu.mem[top], 16);
    uint32_t n = uint32_t(b.tag[0] & 0x7FFF);
    if (n < 3 || n > N_MAX_280) {
        why_refused = "a 0x280 batch of fewer than 3 or more than 36 vertices";
        return false;
    }
    if (const char *why = strip_tag_280(b.tag, n)) {
        why_refused = why;
        return false;
    }
    for (uint32_t q = top + 2; q < top + 2 + 4 * n; q++) {
        if (!vu.written[q % VU_QWORDS]) {
            why_refused = "a 0x280 batch's vertices are not all the block's";
            return false;
        }
    }
    uint32_t ad_at = 0, ad2_at = 0;
    const uint32_t first_triangle = uint32_t(making.triangles.size());
    if (const char *why = ad_packet_280(vu, top + 0xA0, b.ad, ad_at)) {
        why_refused = why;
        return false;
    }
    // the second pass: its gate, then its A+D packet and tag (the same PRIM type: the same triangles)
    if (!vu.written[(top + 0xA4) % VU_QWORDS]) {
        why_refused = "a 0x280 batch's sphere-pass gate (TOP+0xA4) is not the block's";
        return false;
    }
    b.sphere = uint16_t(vu.mem[(top + 0xA4) % VU_QWORDS][2]) != 0;
    if (b.sphere) {
        memcpy(b.tag2, vu.mem[(top + 1) % VU_QWORDS], 16);
        if (const char *why = strip_tag_280(b.tag2, n)) {
            why_refused = why;
            return false;
        }
        if (((b.tag2[0] ^ b.tag[0]) >> 47 & 7) != 0) {
            why_refused = "a 0x280 batch whose second pass is another kind of primitive";
            return false;
        }
        if (const char *why = ad_packet_280(vu, top + 0xA3, b.ad2, ad2_at)) {
            why_refused = why;
            return false;
        }
    }
    b.start = start;
    b.first = uint32_t(making.vertices.size() / 20);
    b.count = n;
    b.alpha_lo = 0; // (the alpha is the draw's colour scale and bias's: not known here)
    b.alpha_hi = 255;
    uint16_t tag_w = uint16_t(b.tag[1] >> 32);
    for (uint32_t k = 0; k < n; k++) {
        for (uint32_t q = 0; q < 4; q++) {
            const uint32_t *src = vu.mem[(top + 2 + 4 * k + q) % VU_QWORDS];
            for (int f = 0; f < 4; f++) {
                making.vertices.push_back(int32_t(src[f]));
            }
        }
        uint16_t set = uint16_t(vu.mem[(top + 4 + 4 * k) % VU_QWORDS][3]);
        uint16_t nw = uint16_t(vu.mem[(top + 3 + 4 * k) % VU_QWORDS][3]);
        making.vertices.push_back(int32_t(k));
        making.vertices.push_back(k == 0 ? tag_w != 0 : set != 0);
        making.vertices.push_back(k == n - 1 ? 0 : nw);
        making.vertices.push_back(int32_t(n));
    }
    // the triangles, as take_batch's (the last vertex's normal w is not ORed in: its ADC never the data's)
    uint32_t type = uint32_t(b.tag[0] >> 47) & 7;
    for (uint32_t k = 2; k < n; k++) {
        bool adc = k < n - 1 && (uint16_t(vu.mem[(top + 3 + 4 * k) % VU_QWORDS][3]) & 0x8000) != 0;
        if (adc || (type == 3 && k % 3 != 2)) {
            continue;
        }
        making.triangles.push_back(uint8_t(type == 5 ? 0 : k - 2));
        making.triangles.push_back(uint8_t(k - 1));
        making.triangles.push_back(uint8_t(k));
    }
    making.take(b, ad_at, ad2_at, first_triangle);
    return true;
}

// ---- A PATH2 strip (RD_VF_GS_STRIP: the weapon's trail, game/native_draw/nd_arm.c) ----------------
// The block is the GIF packet as the game built it: one PACKED tag with PRE, a triangle strip (PRIM's type
// 4), its registers RGBAQ and XYZ2, then NLOOP vertices of the two qwords. One batch: its tag, the
// vertices as the packet has them (eight words: RGBAQ's qword, XYZ2's; the ADC bit is XYZ2's bit 111,
// word 7 bit 15), the triangles the GS makes of them (a kick with ADC makes none), and the alpha range.
// The renderer writes them as the GIF would.
bool parse_gs_strip(const uint8_t *bytes, uint32_t qwords) {
    if (qwords < 1) {
        why_refused = "a strip without its GIF tag";
        return false;
    }
    uint64_t tag[2];
    memcpy(tag, bytes, 16);
    uint32_t nloop = uint32_t(tag[0] & 0x7FFF), flg = uint32_t(tag[0] >> 58) & 3, nreg = uint32_t(tag[0] >> 60);
    if (flg != 0 || nreg != 2 || (tag[1] & 0xFF) != 0x51 || !((tag[0] >> 46) & 1) || ((tag[0] >> 47) & 7) != 4 ||
        !((tag[0] >> 15) & 1)) {
        why_refused = "not a PACKED strip of RGBAQ and XYZ2 with PRE and EOP";
        return false;
    }
    if (nloop > N_MAX_STRIP || 1 + 2 * nloop != qwords) {
        why_refused = "a strip whose NLOOP is not the block's size";
        return false;
    }
    RdBatch b;
    b.tag[0] = tag[0];
    b.tag[1] = tag[1];
    b.start = RD_PROGRAM_CONTINUE;
    b.first = 0;
    b.count = nloop;
    b.alpha_lo = 255;
    b.alpha_hi = 0;
    const int32_t *v = reinterpret_cast<const int32_t *>(bytes + 16);
    making.vertices.insert(making.vertices.end(), v, v + size_t(nloop) * 8);
    for (uint32_t k = 0; k < nloop; k++) {
        uint32_t a = uint32_t(v[k * 8 + 3]) & 0xFF; // (PACKED RGBAQ: the GS takes the low 8 bits)
        b.alpha_lo = std::min(b.alpha_lo, a);
        b.alpha_hi = std::max(b.alpha_hi, a);
        if (k >= 2 && !(uint32_t(v[k * 8 + 7]) & 0x8000)) {
            making.triangles.push_back(uint8_t(k - 2));
            making.triangles.push_back(uint8_t(k - 1));
            making.triangles.push_back(uint8_t(k));
        }
    }
    making.take(b, 0, 0, 0);
    return true;
}

bool parse_blocks_batches(const uint8_t *bytes, uint32_t qwords, RdVertexFormat fmt) {
    if (fmt == RD_VF_GS_STRIP) {
        return parse_gs_strip(bytes, qwords);
    }
    static VuModel vu; // (the game's thread only)
    memset(vu.written, 0, sizeof(vu.written));
    memset(vu.ever, 0, sizeof(vu.ever));
    uint32_t cl = 1, wl = 1, mode = 0, tops = BUFFER_A;
    bool dbf = false;
    uint32_t row[4] = {};
    size_t words = size_t(qwords) * 4, i = 0;
    const uint32_t *w = reinterpret_cast<const uint32_t *>(bytes);
    while (i < words) {
        uint32_t code = w[i++];
        uint32_t cmd = (code >> 24) & 0x7F, num = (code >> 16) & 0xFF, imm = code & 0xFFFF;
        if (cmd >= 0x60) {
            uint32_t n = num ? num : 256;
            uint32_t vn = (cmd >> 2) & 3, vl = cmd & 3;
            bool masked = (cmd & 0x10) != 0, usn = (imm >> 14) & 1;
            if (masked) {
                why_refused = "a masked UNPACK";
                return false;
            }
            if (wl == 0 || cl < wl) {
                why_refused = "an UNPACK with filling (CL < WL)";
                return false;
            }
            uint32_t need = (n * unpack_bits(cmd) + 31) / 32;
            if (i + need > words) {
                why_refused = "an UNPACK past the block's end";
                return false;
            }
            if (!((imm >> 15) & 1)) {
                why_refused = "an UNPACK to a fixed address (not relative to TOPS)";
                return false;
            }
            uint32_t address = (imm & 0x3FF) + tops;
            const uint8_t *data = reinterpret_cast<const uint8_t *>(w + i);
            for (uint32_t k = 0; k < n; k++) {
                uint32_t q = (address + (k / wl) * cl + k % wl) % VU_QWORDS;
                uint32_t v[4];
                if (vl == 3) {
                    uint16_t h;
                    memcpy(&h, data + k * 2, 2);
                    v[0] = uint32_t(h & 0x1F) << 3;
                    v[1] = uint32_t((h >> 5) & 0x1F) << 3;
                    v[2] = uint32_t((h >> 10) & 0x1F) << 3;
                    v[3] = uint32_t((h >> 15) & 1) << 7;
                } else if (vn == 0) {
                    v[0] = v[1] = v[2] = v[3] = element(data, k, vl, usn);
                } else if (vn == 1) {
                    v[0] = v[2] = element(data, k * 2, vl, usn);
                    v[1] = v[3] = element(data, k * 2 + 1, vl, usn);
                } else if (vn == 2) {
                    v[0] = element(data, k * 3, vl, usn);
                    v[1] = element(data, k * 3 + 1, vl, usn);
                    v[2] = element(data, k * 3 + 2, vl, usn);
                    v[3] = (k + 1) * 3 < need * 32 / (32u >> vl) ? element(data, k * 3 + 3, vl, usn) : 0;
                } else {
                    for (uint32_t f = 0; f < 4; f++) {
                        v[f] = element(data, k * 4 + f, vl, usn);
                    }
                }
                for (int f = 0; f < 4; f++) {
                    if (mode == 1) {
                        v[f] += row[f];
                    } else if (mode == 2) {
                        row[f] += v[f];
                        v[f] = row[f];
                    }
                    vu.mem[q][f] = v[f];
                }
                vu.written[q] = 1;
                vu.ever[q] = 1;
            }
            i += need;
            continue;
        }
        switch (cmd) {
        case 0x00: // NOP
        case 0x06: // MSKPATH3
        case 0x07: // MARK
        case 0x10: // FLUSHE
        case 0x11: // FLUSH
        case 0x13: // FLUSHA
            break;
        case 0x01: // STCYCL
            cl = imm & 0xFF;
            wl = (imm >> 8) & 0xFF;
            break;
        case 0x05: // STMOD
            mode = imm & 3;
            break;
        case 0x02: // OFFSET, BASE, ITOP: the block's own double buffering is not modelled
        case 0x03:
        case 0x04:
            why_refused = "OFFSET, BASE or ITOP in a block";
            return false;
        case 0x14: // MSCAL
        case 0x15: // MSCALF
        case 0x17: { // MSCNT
            uint32_t start = cmd == 0x17 ? RD_PROGRAM_CONTINUE : imm;
            if (!(fmt == RD_VF_FLOAT_SKIN ? take_batch_280(vu, tops, start)
                                          : take_batch(vu, tops, start, fmt == RD_VF_SILHOUETTE))) {
                return false;
            }
            // (VIF1 flips TOPS at each run; what the block writes next goes to the other buffer)
            dbf = !dbf;
            tops = dbf ? BUFFER_B : BUFFER_A;
            memset(vu.written, 0, sizeof(vu.written));
            break;
        }
        case 0x20: // STMASK
            i += 1;
            break;
        case 0x30: // STROW
            if (i + 4 > words) {
                return false;
            }
            memcpy(row, w + i, 16);
            i += 4;
            break;
        case 0x31: // STCOL
            i += 4;
            break;
        default:
            why_refused = "a VIF code a block should not have (MPG, DIRECT ...)";
            return false;
        }
    }
    if (making.batches.empty()) {
        why_refused = "no MSCAL or MSCNT";
        return false;
    }
    return true;
}

bool parse_block(const uint8_t *bytes, uint32_t qwords, RdMeshData &mesh, RdVertexFormat fmt = RD_VF_PACKED16) {
    making.begin();
    if (!parse_blocks_batches(bytes, qwords, fmt)) {
        return false;
    }
    making.finish(mesh);
    return true;
}

#if defined(__arm__) && defined(__ARM_NEON)
// A 32-bit ARM (the PS Vita): the hash below multiplies two 64-bit numbers for every 8 bytes, which such a CPU does in
// several steps, and a full map's models are megabytes a frame (17 ms a vblank of the Vita's game thread). This one
// takes 32 bytes a step with NEON, as XXH3 gathers its stripes: each 64-bit lane adds its data with the halves turned
// round, and the product of its two halves, each first XORed with a key. The keys move on every step, so the same
// bytes at another place give another product. Only its own results are compared (a block's hash against the one kept).
uint64_t hash_bytes(const uint8_t *p, size_t n) {
    static const uint32_t keys[8] = {0xB8FE6C39u, 0x23A44BBEu, 0x7C01812Cu, 0xF721AD1Cu,
                                     0xDED46DE9u, 0x839097DBu, 0x7240A4A4u, 0xB7B3671Fu};
    static const uint32_t steps[4] = {0x9E3779B1u, 0x85EBCA77u, 0xC2B2AE3Du, 0x27D4EB2Fu};
    uint64x2_t a0 = vdupq_n_u64(0x9E3779B97F4A7C15ull ^ n), a1 = vdupq_n_u64(0xC2B2AE3D27D4EB4Full);
    uint32x4_t k0 = vld1q_u32(keys), k1 = vld1q_u32(keys + 4);
    const uint32x4_t step = vld1q_u32(steps);
    auto take = [&](const uint8_t *at) {
        uint32x4_t d0 = vreinterpretq_u32_u8(vld1q_u8(at)), d1 = vreinterpretq_u32_u8(vld1q_u8(at + 16));
        uint64x2_t x0 = vreinterpretq_u64_u32(veorq_u32(d0, k0)), x1 = vreinterpretq_u64_u32(veorq_u32(d1, k1));
        a0 = vaddq_u64(a0, vreinterpretq_u64_u32(vrev64q_u32(d0)));
        a1 = vaddq_u64(a1, vreinterpretq_u64_u32(vrev64q_u32(d1)));
        a0 = vmlal_u32(a0, vmovn_u64(x0), vshrn_n_u64(x0, 32));
        a1 = vmlal_u32(a1, vmovn_u64(x1), vshrn_n_u64(x1, 32));
        k0 = vaddq_u32(k0, step);
        k1 = vaddq_u32(k1, step);
    };
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        // (a block is hashed one frame in 8 and is megabytes from the one before: its lines are asked for four ahead,
        // which runs on into the part's next block)
        __builtin_prefetch(p + i + 128);
        take(p + i);
    }
    if (i < n) {
        uint8_t last[32] = {0};
        memcpy(last, p + i, n - i);
        take(last);
    }
    uint64_t lanes[4];
    vst1q_u64(lanes, a0);
    vst1q_u64(lanes + 2, a1);
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    for (uint64_t lane : lanes) {
        h = (h ^ lane) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 32;
    }
    return h;
}
#else
uint64_t hash_bytes(const uint8_t *p, size_t n) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t v;
        memcpy(&v, p + i, 8);
        h = (h ^ v) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 32;
    }
    for (; i < n; i++) {
        h = (h ^ p[i]) * 0x100000001B3ull;
    }
    return h;
}
#endif

// ---- The mesh cache (the game's thread) ---------------------------------------------------------
struct CacheEntry {
    uint32_t gen;      // the caller's, or the bytes' hash folded (RD_GEN_HASH)
    uint32_t touched;  // rd_mesh_touch since
    uint32_t frame;    // last asked for
    uint32_t format;   // the RdVertexFormat it was asked for (a block asked for as another is parsed again)
    std::shared_ptr<const RdMeshData> mesh; // (null: refused)
    uint32_t keep = 0; // (rd_meshes_keep: not swept before this frame)
};
std::unordered_map<uint32_t, CacheEntry> cache;

#ifdef __vita__
// ---- A part's meshes kept as a list (rd_meshes_from_blocks), the Vita only -------------------------------------
// A look-up of one block costs a Vita 2.6 us (1.1 us with all of it in the cache), and a map's frame asks for
// 4600: 5.9 ms of the 26 its game thread took for a vblank at map 9. So a part's list of meshes is kept, with a
// sum of its blocks' first 0x80 bytes (each block's size, and the GS words the game's code writes: Model_SetTexture,
// Model_SetBlockGsWords, Model_SetPrimBits). The list is given again without more while that sum is the same,
// but the blocks are hashed whole, as on every other host, one frame in 8, at the first call after any mesh of the
// list ended, and at every call for 64 frames after a block gave another mesh than the list had (a block that
// changes every frame, the water's, is then always hashed). So a change outside those first bytes of a block that
// was still shows up to 8 frames late: NOT exact, unlike every other host. A list still for 256 frames is summed one
// frame in 4 and hashed one in 32 (the headers' lines had to be fetched at every call: 1.2 ms a vblank in a full room). KF4_ND_LISTS=0 looks every block up at
// every call.
//
// The list keeps each block's place and hash (2026-12-13: the sum and the look-ups were 6.2 of the game thread's
// 18.3 ms a vblank at map 0). With the places the sum does not have to read a block's size to find the next, so the
// next blocks' lines are asked for while this one is summed (a block is 600 bytes on average: every header is a
// line a Vita has to fetch). With the hashes a block that hashes as it did is the mesh it was, with no look-up in
// the cache: that is the cache's own test (CacheEntry::gen), and what else the cache tests ends the mesh
// (mesh_ended), which the list sees. The cache is asked all the same every list_asks frames, which is what keeps a
// mesh in use from its sweep (rd_begin_frame sets it: a third of the frames a mesh not asked for stays). A look-up is
// 6 us a block on a Vita, of which the hash is one.
uint32_t list_asks = 200;
struct PartBlock {
    RdMesh id;
    uint32_t gen;    // its bytes' hash folded, as the cache has it
    uint32_t offset; // from the part's first block
};
struct PartList {
    bool used = false;
    uint32_t key = 0, count = 0, format = 0, sum = 0, program = 0;
    uint32_t checked = 0;   // the frame its blocks were last hashed in
    uint32_t changed = 0;   // the frame a block last gave another mesh than the list had
    uint32_t stamp = 0;     // mesh_stamp when its meshes were last known to be the cache's
    uint32_t looked_up = 0; // the frame its blocks were last all looked up in the cache
    std::vector<PartBlock> blocks;
};
// The sum of a block's first 0x80 bytes (fewer for a block smaller than that), four steps of the hash's own kind
struct PartSum {
    uint64x2_t a0 = vdupq_n_u64(0x9E3779B97F4A7C15ull), a1 = vdupq_n_u64(0xC2B2AE3D27D4EB4Full);
    uint32x4_t k0 = vcombine_u32(vcreate_u32(0x23A44BBEB8FE6C39ull), vcreate_u32(0xF721AD1C7C01812Cull));
    uint32x4_t k1 = vcombine_u32(vcreate_u32(0x839097DBDED46DE9ull), vcreate_u32(0xB7B3671F7240A4A4ull));
    inline void take(const uint8_t *at) {
        const uint32x4_t step = vcombine_u32(vcreate_u32(0x85EBCA779E3779B1ull), vcreate_u32(0x27D4EB2FC2B2AE3Dull));
        uint32x4_t d0 = vreinterpretq_u32_u8(vld1q_u8(at)), d1 = vreinterpretq_u32_u8(vld1q_u8(at + 16));
        uint64x2_t x0 = vreinterpretq_u64_u32(veorq_u32(d0, k0)), x1 = vreinterpretq_u64_u32(veorq_u32(d1, k1));
        a0 = vaddq_u64(a0, vreinterpretq_u64_u32(vrev64q_u32(d0)));
        a1 = vaddq_u64(a1, vreinterpretq_u64_u32(vrev64q_u32(d1)));
        a0 = vmlal_u32(a0, vmovn_u64(x0), vshrn_n_u64(x0, 32));
        a1 = vmlal_u32(a1, vmovn_u64(x1), vshrn_n_u64(x1, 32));
        k0 = vaddq_u32(k0, step);
        k1 = vaddq_u32(k1, step);
    }
    inline void block(const uint8_t *at, uint32_t qwc) {
        if (qwc >= 7) {
            take(at);
            take(at + 32);
            take(at + 64);
            take(at + 96);
        } else {
            uint8_t small[128] = {0};
            memcpy(small, at, size_t(qwc + 1) * 16);
            take(small);
            take(small + 32);
            take(small + 64);
            take(small + 96);
        }
    }
    inline uint32_t folded() const {
        uint64_t lanes[4];
        vst1q_u64(lanes, a0);
        vst1q_u64(lanes + 2, a1);
        uint64_t h = 0x9E3779B97F4A7C15ull;
        for (uint64_t lane : lanes) {
            h = (h ^ lane) * 0xFF51AFD7ED558CCDull;
            h ^= h >> 32;
        }
        return uint32_t(h);
    }
};
// (the lines of a block's first 0x80 bytes: a line is 32 bytes and a block starts on any 16)
inline void part_ask_for(const uint8_t *at) {
    __builtin_prefetch(at);
    __builtin_prefetch(at + 32);
    __builtin_prefetch(at + 64);
    __builtin_prefetch(at + 96);
    __builtin_prefetch(at + 127);
}
constexpr uint32_t PART_LISTS = 8192, ENDED_STAMPS = 16384;
std::vector<PartList> part_lists(PART_LISTS);
// A part's list is one of the two at its place: its own if one is, else the one not hashed for longer. (With one
// list a place, two parts of a map that shared it took it from each other at every call, and a list taken is every
// block looked up: a third of the look-ups at map 0.)
inline PartList *part_list(uint32_t key, uint32_t count, uint32_t format) {
    const uint32_t at = (((key >> 4) * 2654435761u + format * 0x9E3779B1u) >> 19) & ~1u;
    PartList *a = &part_lists[at], *b = a + 1;
    if (a->used && a->key == key && a->count == count && a->format == format) {
        return a;
    }
    if (b->used && b->key == key && b->count == count && b->format == format) {
        return b;
    }
    if (!a->used || !b->used) {
        return a->used ? b : a;
    }
    return int32_t(a->checked - b->checked) <= 0 ? a : b;
}
// a mesh id that ended (parsed again, or not asked for in 600 frames) stamps its place: a list with an id whose
// place was stamped after the list was checked looks its blocks up again (another id of that place may have ended)
std::vector<uint32_t> ended_stamps(ENDED_STAMPS);
uint32_t mesh_stamp = 0;
void mesh_ended(RdMesh id) {
    ended_stamps[id % ENDED_STAMPS] = ++mesh_stamp;
}
#else
void mesh_ended(RdMesh) {}
#endif
std::unordered_map<RdMesh, std::shared_ptr<const RdMeshData>> by_id; // (the meshes cache holds)
RdMesh next_id = 1;
// The meshes of the last ids asked for, by the id's low bits: rd_draw asks for every mesh of every draw of every
// frame, and a look-up in by_id is two cache lines a Vita has to fetch. An entry is its mesh's while the mesh is in
// by_id (mesh_gone clears it).
constexpr uint32_t RECENT_IDS = 4096;
struct RecentId {
    RdMesh id = 0;
    const RdMeshData *mesh = nullptr;
};
std::vector<RecentId> recent_ids(RECENT_IDS);
inline const RdMeshData *mesh_by_id(RdMesh id) {
    RecentId &r = recent_ids[id % RECENT_IDS];
    if (r.id == id && r.mesh) {
        return r.mesh;
    }
    auto it = by_id.find(id);
    if (it == by_id.end()) {
        return nullptr;
    }
    r.id = id;
    r.mesh = it->second.get();
    return r.mesh;
}
// A frame's slot names its meshes by address and does not own them (a shared_ptr copied into the slot for every mesh
// of every draw, and let go when the slot is taken again, was a cache line of another mesh's fetched twice a mesh a
// frame: 1.5 ms a vblank of the game's thread at a full map on a Vita). So a mesh that leaves by_id is kept here
// until every frame that could name it has had its slot taken again: SLOTS frames, as the slots' own holds kept it.
struct Retired {
    uint32_t frame;
    std::shared_ptr<const RdMeshData> mesh;
};
std::vector<Retired> retired;
uint32_t frame_count_now();
uint64_t held_bytes(const RdMeshData &mesh) { return mesh.store_bytes + mesh.block.capacity() + sizeof(RdMeshData); }
void mesh_gone(const std::shared_ptr<const RdMeshData> &mesh) {
    RecentId &r = recent_ids[mesh->id % RECENT_IDS];
    if (r.id == mesh->id) {
        r = RecentId();
    }
    retired.push_back({frame_count_now(), mesh});
    by_id.erase(mesh->id);
    rd_stats.mesh_bytes -= held_bytes(*mesh);
}

// ---- KF4_ND_DUMP=FILE (debug only; NATIVE_DRAW.md's open questions, P0-3) ------------------------
// A text file of what the core is handed, for tools/nd_measure.py: per frame "F serial parsed reparsed
// hashed_bytes hash_ns parse_ns"; per new mesh "M id key batches", then per batch "B start prim alpha_lo alpha_hi
// count" + "A reg value ..." + "V x y z w a ..." (positions, ITOF0 as VU1 reads them, and the colour's alpha) + "T i j k ...";
// per draw "D kind id0 id1 id2 m[16] meshes...", and the adapter's notes (rd_dump_note). Off: nothing.
struct Dump {
    FILE *f = nullptr;
    bool checked = false;
    uint64_t parsed = 0, reparsed = 0, hashed = 0, hash_ns = 0, parse_ns = 0;
    std::unordered_map<RdMesh, bool> written;
    FILE *file() {
        if (!checked) {
            checked = true;
            const char *path = getenv("KF4_ND_DUMP");
            if (path && *path) {
                f = fopen(path, "w");
            }
        }
        return f;
    }
} dump;

void dump_mesh(const RdMeshData &m) {
    FILE *f = dump.f;
    fprintf(f, "M %u %#x %zu\n", m.id, m.key, m.batches.size());
    for (const RdBatch &b : m.batches) {
        fprintf(f, "B %#x %#llx %u %u %u\n", b.start, (unsigned long long)((b.tag[0] >> 47) & 0x7FF), b.alpha_lo,
                b.alpha_hi, b.count);
        fprintf(f, "A");
        for (uint64_t v : b.ad) {
            fprintf(f, " %#llx", (unsigned long long)v);
        }
        fprintf(f, "\nV");
        for (uint32_t k = 0; k < b.count; k++) {
            int32_t room[32];
            const uint32_t words = rd_vertex_words(m.format);
            const int32_t *v = m.vertices.words(size_t(b.first + k) * words, words, room);
            fprintf(f, " %d %d %d %d %d", v[0], v[1], v[2], v[3], v[m.format == RD_VF_GS_STRIP ? 3 : 15]);
        }
        fprintf(f, "\nT");
        for (uint8_t t : b.triangles) {
            fprintf(f, " %u", t);
        }
        fprintf(f, "\n");
    }
}

// ---- The side buffer ----------------------------------------------------------------------------
#ifdef __vita__
// (a frame's draws at a full map are a third of a megabyte: a Vita keeps few frames of them. The renderer is at most
// two frames behind the game)
const uint32_t SLOTS = 8;
#else
const uint32_t SLOTS = 128; // (a power of two: the 24-bit serial wraps onto the same slot)
#endif
#ifdef __vita__
// On a Vita the two threads meet at this lock some 1500 times a vblank at a full map, each time for a few words'
// work, and a std::mutex that is held puts the other thread to sleep in the kernel: 1.8 ms a vblank at map 9
// (2026-12-13). There the waiting thread spins, and gives its core up only when the holder seems to be off its own.
struct SlotsLock {
    std::atomic_flag held = ATOMIC_FLAG_INIT;
    void lock() {
        for (uint32_t spins = 0; held.test_and_set(std::memory_order_acquire); spins++) {
            if (spins >= 4096) {
                std::this_thread::yield();
            }
        }
    }
    void unlock() { held.clear(std::memory_order_release); }
};
#else
using SlotsLock = std::mutex;
#endif
// The game's thread writes the slot of its frame while the DMA thread reads older ones (rd_fetch, once a draw). Whoever
// writes a slot holds slots_lock and then the slot's own; rd_fetch holds the slot's alone, so it waits only for a
// write of the frame it reads, not for every rd_draw of the frame being built (on a Vita that wait was 1.8 ms a
// vblank at a full map: the stage "the record fetched", docs/port/VITA.md).
struct Slot {
    uint32_t serial = 0;
    std::vector<RdDraw> draws;
    std::vector<uint32_t> first_mesh; // each draw's first in meshes
    std::vector<const RdMeshData *> meshes; // (not owned: `retired`)
    std::vector<RdCamera> cameras;
    SlotsLock lock;
};
SlotsLock slots_lock;
Slot slots[SLOTS];
uint32_t serial = 0; // the frame's (24 bits in a handle)
uint32_t frame_count = 0;
uint32_t frame_count_now() {
    return frame_count;
}
// the consumer (the PC renderer): the last frame whose RD_ND_FRAME mark it has met (rd_consumer_frame)
std::atomic<uint32_t> consumer_frame{0};
std::atomic<bool> consumer{false};
std::atomic<uint64_t> drawn{0}; // rd_draw's calls (rd_capture_poll looks for new ones)

} // namespace

// The gen of a block asked for with RD_GEN_HASH: its bytes' hash folded
static uint32_t gen_of_block(const uint8_t *bytes, uint32_t qwords) {
    auto t0 = dump.file() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
    uint64_t h = hash_bytes(bytes, size_t(qwords) * 16);
    rd_stats.hash_bytes += uint64_t(qwords) * 16;
    if (dump.f) { // (KF4_ND_DUMP)
        dump.hash_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        dump.hashed += uint64_t(qwords) * 16;
    }
    return uint32_t(h ^ (h >> 32)) | 1u;
}

// KF4_ENTER_LOG=1: the frames that make many meshes, and why each was not there: never made, let go by the sweep, or made
// from other bytes (the key is the block's place in memory)
struct MadeLog {
    struct Frame {
        uint32_t made, qwords, first, swept, other_bytes, other_format;
        uint32_t formats[4]; // (RdVertexFormat)
        uint32_t lowest, highest;
    };
    std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> known; // a key: its gen and format when made
    Frame now{};
    uint32_t frame = 0;
    bool on() {
        static const bool set = getenv("KF4_ENTER_LOG") != nullptr;
        return set;
    }
    void end() {
        if (now.made >= 40) {
            fprintf(stderr, "[made] frame %u: %u meshes, %u KB: %u never made before, %u let go since, %u of other bytes, %u made as another format; %u packed, %u skinned, %u silhouettes; places %#x to %#x; %u KB held%s\n",
                    frame, now.made, now.qwords / 64, now.first, now.swept, now.other_bytes, now.other_format,
                    now.formats[0], now.formats[1], now.formats[3], now.lowest, now.highest,
                    unsigned(rd_stats.mesh_bytes / 1024), __atomic_load_n(&rd_heap_tight, __ATOMIC_RELAXED) ? ", the heap nearly full" : "");
        }
        now = Frame{};
        now.lowest = ~0u;
    }
    void made(uint32_t key, uint32_t gen, uint32_t format, uint32_t qwords, bool ahead) {
        if (frame != frame_count) {
            end();
            frame = frame_count;
        }
        auto it = known.find(key);
        if (!ahead) {
            now.made++;
            now.qwords += qwords;
            now.formats[format == RD_VF_PACKED16 ? 0 : format == RD_VF_FLOAT_SKIN ? 1 : format == RD_VF_SILHOUETTE ? 3 : 2]++;
            now.lowest = std::min(now.lowest, key);
            now.highest = std::max(now.highest, key);
            if (it == known.end()) {
                now.first++;
            } else if (it->second.second != format) {
                now.other_format++;
            } else if (it->second.first != gen) {
                now.other_bytes++;
            } else {
                now.swept++;
            }
        }
        known[key] = {gen, format};
    }
};
MadeLog made_log;
extern "C" int rd_making_ahead;
int rd_making_ahead = 0; // (nd_ahead.c, while it makes them: not counted by MadeLog)

// rd_mesh_from_block with the gen worked out
static RdMesh mesh_from_block(const uint8_t *bytes, uint32_t qwords, uint32_t key, uint32_t want, RdVertexFormat fmt) {
    auto it = cache.find(key);
    bool hit = it != cache.end() && it->second.gen == want && !it->second.touched && it->second.format == uint32_t(fmt);
    if (dump.f && !hit) { // (KF4_ND_DUMP)
        dump.parsed++;
        if (it != cache.end()) {
            dump.reparsed++;
            fprintf(dump.f, "P %#x %u\n", key, qwords);
        }
    }
    if (hit) {
        it->second.frame = frame_count;
        rd_stats.mesh_hits++;
        if (!it->second.mesh) {
            why_refused = "refused before";
            return 0;
        }
        return it->second.mesh->id;
    }
    PortGameStage parsing(GST_PARSE);
    if (made_log.on()) {
        made_log.made(key, want, uint32_t(fmt), qwords, rd_making_ahead != 0);
    }
    auto mesh = std::make_shared<RdMeshData>();
    mesh->key = key;
    mesh->gen = want;
    rd_stats.meshes_parsed++;
    auto p0 = dump.f ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
    bool ok = (fmt == RD_VF_PACKED16 || fmt == RD_VF_FLOAT_SKIN || fmt == RD_VF_GS_STRIP || fmt == RD_VF_SILHOUETTE) &&
              parse_block(bytes, qwords, *mesh, fmt);
    if (dump.f) { // (KF4_ND_DUMP)
        dump.parse_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - p0).count());
    }
    if (fmt != RD_VF_PACKED16 && fmt != RD_VF_FLOAT_SKIN && fmt != RD_VF_GS_STRIP && fmt != RD_VF_SILHOUETTE) {
        why_refused = "not a vertex format the parser knows";
    }
    CacheEntry &e = cache[key];
    if (e.mesh) {
        mesh_ended(e.mesh->id);
        mesh_gone(e.mesh);
    }
    e.gen = want;
    e.touched = 0;
    e.frame = frame_count;
    e.format = uint32_t(fmt);
    if (!ok) {
        e.mesh.reset();
        rd_stats.mesh_unsupported++;
        static const char *log = getenv("KF4_ND_LOG");
        if (log) {
            fprintf(stderr, "[nd] block %#x (%u qwords) refused: %s\n", key, qwords, why_refused);
        }
        return 0;
    }
#ifdef __vita__
    static const bool keep_block = getenv("KF4_GS_CAPTURE") != nullptr;
#else
    const bool keep_block = true;
#endif
    if (keep_block) {
        mesh->block.assign(bytes, bytes + size_t(qwords) * 16);
    }
    mesh->format = uint32_t(fmt);
    mesh->id = next_id++;
    if (next_id == 0) {
        next_id = 1;
    }
    e.mesh = mesh;
#ifdef __vita__
    // (room for more than a game has met, so that no frame moves all of them into a larger table)
    static const bool roomy = (by_id.reserve(16384), cache.reserve(16384), true);
    (void)roomy;
#endif
    by_id[mesh->id] = mesh;
    rd_stats.meshes_held = by_id.size();
    rd_stats.mesh_bytes += held_bytes(*mesh);
    return mesh->id;
}

extern "C" RdMesh rd_mesh_from_block(const void *block, uint32_t qwords, uint32_t key, uint32_t gen, RdVertexFormat fmt) {
    const uint8_t *bytes = static_cast<const uint8_t *>(block);
    return mesh_from_block(bytes, qwords, key, gen == RD_GEN_HASH ? gen_of_block(bytes, qwords) : gen, fmt);
}

extern "C" int rd_meshes_from_blocks(const void *first, uint32_t count, uint32_t key, RdVertexFormat fmt, RdMesh *meshes,
                                     uint32_t *program) {
    PortGameStage finding(GST_LISTS);
    const uint8_t *block = static_cast<const uint8_t *>(first);
#ifdef __vita__
    static const bool lists = !getenv("KF4_ND_LISTS") || atoi(getenv("KF4_ND_LISTS")) != 0;
    PartList *list = nullptr;
    uint32_t sum = 0;
    bool known = false;
    if (lists && count != 0) {
        list = part_list(key, count, uint32_t(fmt));
        known = list->used && list->key == key && list->count == count && list->format == uint32_t(fmt);
        // are the list's meshes still the cache's? (none ended since they were last known to be)
        auto living = [&]() {
            bool live = list->stamp == mesh_stamp;
            if (!live) {
                const PartBlock *b = list->blocks.data();
                live = true;
                for (uint32_t j = 0; j < count && live; j++) {
                    live = int32_t(ended_stamps[b[j].id % ENDED_STAMPS] - list->stamp) <= 0;
                }
                if (live) {
                    list->stamp = mesh_stamp;
                }
            }
            return live;
        };
        // (one that has not changed for long is not even summed but one frame in 4: every call of that frame, so that a
        // model drawn twice with two pictures is seen to be)
        const bool long_still = known && frame_count - list->changed > 256;
        if (long_still && ((frame_count + (key >> 4)) & 3) != 0 && frame_count - list->checked < 40 && living()) {
            const PartBlock *b = list->blocks.data();
            for (uint32_t j = 0; j < count; j++) {
                meshes[j] = b[j].id;
            }
            *program = list->program;
            rd_stats.mesh_hits += count;
            return 1;
        }
        // the sum, by the places the list has while each block is as long as it was, else by each block's size
        PartSum summed;
        bool placed = known;
        if (known) {
            const PartBlock *b = list->blocks.data();
            const uint32_t ahead = 3;
            for (uint32_t j = 0; j < ahead && j < count; j++) {
                part_ask_for(block + b[j].offset);
            }
            for (uint32_t j = 0; j < count; j++) {
                const uint8_t *at = block + b[j].offset;
                if (j + ahead < count) {
                    part_ask_for(block + b[j + ahead].offset);
                }
                uint32_t qwc;
                memcpy(&qwc, at, 4);
                qwc &= 0xFFFF;
                if (j + 1 < count && b[j + 1].offset != b[j].offset + (qwc + 1) * 16) {
                    placed = false; // (a block of another length: the places after it are not these)
                    break;
                }
                summed.block(at, qwc);
            }
        }
        if (!placed) {
            summed = PartSum();
            const uint8_t *at = block;
            for (uint32_t j = 0; j < count; j++) {
                uint32_t qwc;
                memcpy(&qwc, at, 4);
                qwc &= 0xFFFF;
                summed.block(at, qwc);
                at += size_t(qwc + 1) * 16;
            }
        }
        sum = summed.folded();
        if (placed) {
            PartBlock *b = list->blocks.data();
            const bool live = living();
            if (live && list->sum == sum && frame_count - list->changed > 64 &&
                frame_count - list->checked < (long_still ? 40u : 16u) &&
                (list->checked == frame_count || ((frame_count + (key >> 4)) & (long_still ? 31 : 7)) != 0)) {
                for (uint32_t j = 0; j < count; j++) {
                    meshes[j] = b[j].id;
                }
                *program = list->program;
                rd_stats.mesh_hits += count;
                return 1;
            }
            if (live && frame_count - list->looked_up < list_asks) {
                // each block hashed: one that hashes as it did is the mesh it was, another is looked up
                bool same = true;
                for (uint32_t j = 0; j < count; j++) {
                    const uint8_t *at = block + b[j].offset;
                    uint32_t qwc;
                    memcpy(&qwc, at, 4);
                    qwc &= 0xFFFF;
                    const uint32_t gen = gen_of_block(at + 0x10, qwc);
                    if (gen == b[j].gen) {
                        meshes[j] = b[j].id;
                        rd_stats.mesh_hits++;
                        continue;
                    }
                    // (this ends the block's old mesh and no other: the list's others are the cache's as before)
                    meshes[j] = mesh_from_block(at + 0x10, qwc, key + b[j].offset, gen, fmt);
                    if (meshes[j] == 0) {
                        list->used = false;
                        return 0;
                    }
                    same = same && meshes[j] == b[j].id;
                    b[j].id = meshes[j];
                    b[j].gen = gen;
                    if (j == 0) {
                        list->program = rd_mesh_program(meshes[0]);
                    }
                }
                if (!same) {
                    list->changed = frame_count;
                }
                list->sum = sum;
                list->checked = frame_count;
                list->stamp = mesh_stamp;
                *program = list->program;
                return 1;
            }
        }
    }
    static std::vector<PartBlock> looked_up; // (the game's thread's alone)
    if (list) {
        looked_up.resize(count);
    }
#endif
    const uint8_t *at = block;
    for (uint32_t j = 0; j < count; j++) {
        uint32_t qwc;
        memcpy(&qwc, at, 4);
        qwc &= 0xFFFF;
#ifdef __vita__
        if (list) {
            const uint32_t gen = gen_of_block(at + 0x10, qwc);
            meshes[j] = mesh_from_block(at + 0x10, qwc, key + uint32_t(at - block), gen, fmt);
            looked_up[j] = {meshes[j], gen, uint32_t(at - block)};
        } else
#endif
        {
            meshes[j] = rd_mesh_from_block(at + 0x10, qwc, key + uint32_t(at - block), RD_GEN_HASH, fmt);
        }
        if (meshes[j] == 0) {
#ifdef __vita__
            if (list) {
                list->used = false;
            }
#endif
            return 0;
        }
        at += size_t(qwc + 1) * 16;
    }
    *program = count ? rd_mesh_program(meshes[0]) : RD_PROGRAM_CONTINUE;
#ifdef __vita__
    if (list) {
        bool same = known;
        for (uint32_t j = 0; j < count && same; j++) {
            same = list->blocks[j].id == meshes[j];
        }
        if (!known) {
            list->changed = frame_count - 65; // (a list not kept before: taken as still)
        } else if (!same) {
            list->changed = frame_count;
        }
        list->used = true;
        list->key = key;
        list->count = count;
        list->format = uint32_t(fmt);
        list->sum = sum;
        list->program = *program;
        list->checked = frame_count;
        list->looked_up = frame_count;
        list->stamp = mesh_stamp;
        list->blocks.assign(looked_up.begin(), looked_up.end());
    }
#endif
    return 1;
}

extern "C" int rd_dump_enabled(void) {
    return dump.file() != nullptr;
}

extern "C" void rd_dump_note(const char *line) {
    if (dump.file()) {
        fprintf(dump.f, "%s\n", line);
    }
}

extern "C" void rd_mesh_touch(uint32_t key) {
    auto it = cache.find(key);
    if (it != cache.end()) {
        if (it->second.mesh) {
            mesh_ended(it->second.mesh->id); // (the next look-up parses it again: no list kept of it holds)
        }
        it->second.touched = 1;
    }
}

extern "C" const char *rd_mesh_why(void) {
    return why_refused;
}

bool rd_batch_280_from_vu(const uint32_t (*mem)[4], uint32_t top, uint32_t start, RdMeshData &mesh) {
    static VuModel vu; // (kf4-gsreplay's thread only)
    memcpy(vu.mem, mem, sizeof(vu.mem));
    memset(vu.written, 1, sizeof(vu.written));
    mesh.format = RD_VF_FLOAT_SKIN;
    making.begin();
    const bool taken = take_batch_280(vu, top % VU_QWORDS, start);
    if (taken) {
        making.finish(mesh);
    }
    return taken;
}

bool rd_batch_from_vu(const uint32_t (*mem)[4], uint32_t top, uint32_t start, RdMeshData &mesh) {
    static VuModel vu; // (kf4-gsreplay's thread only)
    memcpy(vu.mem, mem, sizeof(vu.mem));
    memset(vu.written, 1, sizeof(vu.written));
    memset(vu.ever, 1, sizeof(vu.ever));
    mesh.format = RD_VF_PACKED16;
    making.begin();
    const bool taken = take_batch(vu, top % VU_QWORDS, start);
    if (taken) {
        making.finish(mesh);
    }
    return taken;
}

bool rd_batch_5a0_from_vu(const uint32_t (*mem)[4], uint32_t top, uint32_t start, RdMeshData &mesh) {
    static VuModel vu; // (kf4-gsreplay's thread only)
    memcpy(vu.mem, mem, sizeof(vu.mem));
    memset(vu.written, 1, sizeof(vu.written));
    memset(vu.ever, 1, sizeof(vu.ever));
    mesh.format = RD_VF_SILHOUETTE;
    making.begin();
    const bool taken = take_batch(vu, top % VU_QWORDS, start, true);
    if (taken) {
        making.finish(mesh);
    }
    return taken;
}

extern "C" int rd_mesh_runs_program(RdMesh mesh, uint32_t program) {
    auto it = by_id.find(mesh);
    if (it == by_id.end()) {
        return 0;
    }
    for (const RdBatch &b : it->second->batches) {
        if (b.start != RD_PROGRAM_CONTINUE && b.start != program) {
            return 0;
        }
    }
    return 1;
}

bool rd_parse_block(const void *block, uint32_t qwords, RdVertexFormat fmt, RdMeshData &mesh) {
    mesh.format = uint32_t(fmt);
    return parse_block(static_cast<const uint8_t *>(block), qwords, mesh, fmt);
}

extern "C" uint32_t rd_mesh_program(RdMesh mesh) {
    auto it = by_id.find(mesh);
    return it == by_id.end() || it->second->batches.empty() ? RD_PROGRAM_CONTINUE : it->second->batches[0].start;
}

#ifndef __vita__
// KF4_ND_HASH=FILE (debug only, not on a Vita): a line for each of the game's frames with the count of the draws handed
// over and two hashes of them: of all but the turns (RdDraw.turn), cameras and meshes with it, and of the turns; then the
// count and hash of the shadows' (those wholly out of view are left out: KF4_ND_BOXES, KF4_SKIN_SKIP). Two
// builds whose files are the same drew the same: what `tools/arm32/compare.py` does for the VU1 path, which the native
// draws do not take. The meshes go in by their blocks' bytes, as their ids are by the order of the look-ups. A 32-bit
// build's file is a 64-bit one's too.
struct DrawHash {
    FILE *f = nullptr;
    bool checked = false;
    uint32_t draws = 0, shadows = 0;
    uint64_t rest = 0, turns = 0, shadow = 0;
    std::unordered_map<uint32_t, uint64_t> blocks;
    std::vector<uint32_t> models[2]; // (id[0] of the draws so far; the shadows')
    bool on() {
        if (!checked) {
            checked = true;
            const char *path = getenv("KF4_ND_HASH");
            f = path && *path ? fopen(path, "w") : nullptr;
        }
        return f != nullptr;
    }
    static void add(uint64_t &h, const void *data, size_t size) {
        const uint8_t *at = static_cast<const uint8_t *>(data);
        for (; size >= 4; size -= 4, at += 4) {
            uint32_t word;
            memcpy(&word, at, 4);
            h = (h ^ word) * 0x100000001B3ull;
            h ^= h >> 31;
        }
    }
    void frame() {
        if (on()) {
            fprintf(f, "%u %u %016llx %016llx %u %016llx\n", serial, draws, (unsigned long long)rest, (unsigned long long)turns,
                    shadows, (unsigned long long)shadow);
            fflush(f);
        }
        draws = shadows = 0;
        rest = turns = shadow = 0;
        models[0].clear();
        models[1].clear();
    }
    void draw(const RdDraw &d, const RdCamera &camera, const std::vector<const RdMeshData *> &meshes) {
        RdDraw other = d;
        uint64_t &rest = d.kind == RD_KIND_SHADOW ? shadow : this->rest;
        if (d.kind != RD_KIND_SHADOW) { // (it has none)
            add(turns, d.turn, sizeof(d.turn));
        }
        memset(other.turn, 0, sizeof(other.turn));
        other.mesh_count = 0;
        // (whose draw it is: an address, another in another build. Its number among the frame's instead)
        std::vector<uint32_t> &ids = models[d.kind == RD_KIND_SHADOW];
        size_t whose = 0;
        while (whose < ids.size() && ids[whose] != d.id[0]) {
            whose++;
        }
        if (whose == ids.size()) {
            ids.push_back(d.id[0]);
        }
        other.id[0] = uint32_t(whose);
        add(rest, &other, sizeof(other));
        add(rest, &camera, sizeof(camera));
        for (const RdMeshData *m : meshes) {
            uint64_t &h = blocks[m->id]; // (m->gen is another number in 32 bits)
            if (h == 0) {
                h = m->format;
                add(h, m->block.data(), m->block.size());
            }
            add(rest, &h, sizeof(h));
        }
        (d.kind == RD_KIND_SHADOW ? shadows : draws)++;
    }
} draw_hash;
#endif

extern "C" uint64_t rd_begin_frame(void) {
    // The slot this frame takes was a frame's SLOTS ago: if the consumer has not got that far (its
    // pictures between are drawn a frame after it), wait for it. (The GS's ring of 64 MB holds some 50
    // frames of play: this is a guard that should not be met. Not for ever: after 2 s the draws go.)
    uint32_t next = (serial + 1) & 0xFFFFFF;
    if (consumer.load() && !slots[next % SLOTS].draws.empty()) {
        auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (((consumer_frame.load() - slots[next % SLOTS].serial) & 0xFFFFFF) < 2 ||
               ((consumer_frame.load() - slots[next % SLOTS].serial) & 0x800000)) {
            if (std::chrono::steady_clock::now() > until) {
                rd_stats.waits_given_up++;
                break;
            }
            rd_stats.waits++;
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }
    std::lock_guard<SlotsLock> g(slots_lock);
#ifndef __vita__
    draw_hash.frame(); // (KF4_ND_HASH: the frame before's)
#endif
    serial = next;
    frame_count++;
    if (dump.file()) { // (KF4_ND_DUMP: the frame before's counts, then this frame's serial)
        fprintf(dump.f, "F %u %llu %llu %llu %llu %llu\n", serial, (unsigned long long)dump.parsed,
                (unsigned long long)dump.reparsed, (unsigned long long)dump.hashed, (unsigned long long)dump.hash_ns,
                (unsigned long long)dump.parse_ns);
        dump.parsed = dump.reparsed = dump.hashed = dump.hash_ns = dump.parse_ns = 0;
        fflush(dump.f);
    }
    Slot &s = slots[serial % SLOTS];
    {
        std::lock_guard<SlotsLock> gs(s.lock);
        s.serial = serial;
        s.draws.clear();
        s.first_mesh.clear();
        s.meshes.clear();
        s.cameras.clear();
    }
    // (the meshes that left by_id SLOTS frames ago or more: no slot names one now)
    if (!retired.empty()) {
        size_t kept = 0;
        for (size_t i = 0; i < retired.size(); i++) {
            if (frame_count - retired[i].frame < SLOTS) {
                if (kept != i) {
                    retired[kept] = std::move(retired[i]);
                }
                kept++;
            }
        }
        retired.resize(kept);
    }
    // Meshes not asked for in a while leave the cache (a slot that still names one keeps it alive): a 64th of it looked at
    // each frame. (All of it every 64 frames took the frame that did 3.4 to 5 ms longer on a Vita, every two seconds.)
#ifdef __vita__
    // (While there is room nothing is let go for its age, and who comes back after minutes finds a map's models: up to
    // 8 MB held; until 2026-12-24 80 seconds unseen was enough with 3 MB held, and an area come back to took 60 ms in two
    // frames. Then what has not been seen for 80 s goes. A Vita's heap is 100 MB for everything: past 11 MB of meshes
    // only the last 96 frames' stay. A part's list then asks the cache again within 40 frames, so a mesh in use is never
    // that old. On 2026-12-13 twelve maps loaded one after another held 25 MB of them, and the heap ran out.)
    static uint64_t keep_frames = 2400;
    if (frame_count % 64 == 0) {
        const bool tight = rd_stats.mesh_bytes > (11u << 20) || __atomic_load_n(&rd_heap_tight, __ATOMIC_RELAXED);
        static const bool by_age = getenv("KF4_MESHES_BY_AGE") && atoi(getenv("KF4_MESHES_BY_AGE")) != 0; // (as before)
        keep_frames = tight ? 96 : by_age || rd_stats.mesh_bytes > (8u << 20) ? 2400 : ~0u;
        if (tight && list_asks != 32) {
            // (until now a part's list asked the cache for its meshes every 200 frames, with 8 for its turn: one
            // asked for that lately may be in use, and counts as asked for now)
            for (auto &e : cache) {
                if (frame_count - e.second.frame <= 200 + 8) {
                    e.second.frame = frame_count;
                }
            }
        }
        list_asks = tight ? 32 : 200;
    }
#else
    const uint64_t keep_frames = 600;
#endif
    if (keep_frames != ~0u && !cache.empty()) {
        static std::vector<uint32_t> old; // (their keys)
        const size_t buckets = cache.bucket_count(), turn = size_t(frame_count % 64);
        old.clear();
        for (size_t b = buckets * turn / 64, end = buckets * (turn + 1) / 64; b < end; b++) {
            for (auto it = cache.begin(b); it != cache.end(b); ++it) {
                if (frame_count - it->second.frame > keep_frames && frame_count >= it->second.keep) {
                    old.push_back(it->first);
                }
            }
        }
        for (const uint32_t key : old) {
            auto it = cache.find(key);
            if (it->second.mesh) {
                mesh_ended(it->second.mesh->id);
                mesh_gone(it->second.mesh);
            }
            cache.erase(it);
        }
    }
    rd_stats.meshes_held = by_id.size();
    return (uint64_t(RD_ND_FRAME) << 56) | serial;
}

extern "C" int rd_meshes_keep(const RdMesh *meshes, uint32_t count, uint32_t frames) {
    // (a map's own made ready ahead are kept up to 12 MB, and not while the heap
    // is nearly full: with 20, the copies of the upload blocks and the texture store, 16 maps loaded one after another
    // ran a Vita's heap out, 2026-12-21)
    if (rd_stats.mesh_bytes > (12u << 20) || __atomic_load_n(&rd_heap_tight, __ATOMIC_RELAXED)) {
        return 0;
    }
    for (uint32_t i = 0; i < count; i++) {
        if (const RdMeshData *mesh = mesh_by_id(meshes[i])) {
            auto it = cache.find(mesh->key);
            if (it != cache.end()) {
                it->second.keep = frame_count + frames;
            }
        }
    }
    return 1;
}

extern "C" void rd_consumer_frame(uint64_t value) {
    consumer_frame.store(uint32_t(value) & 0xFFFFFF);
    consumer.store(true);
}

extern "C" uint32_t rd_camera(const RdCamera *c) {
    std::lock_guard<SlotsLock> g(slots_lock);
    Slot &s = slots[serial % SLOTS];
    std::lock_guard<SlotsLock> gs(s.lock);
    if (!s.cameras.empty() && memcmp(&s.cameras.back(), c, sizeof(*c)) == 0) {
        return uint32_t(s.cameras.size() - 1);
    }
    s.cameras.push_back(*c);
    return uint32_t(s.cameras.size() - 1);
}

extern "C" uint64_t rd_draw(const RdDraw *d, const RdMesh *meshes, uint32_t count) {
    std::lock_guard<SlotsLock> g(slots_lock);
    Slot &s = slots[serial % SLOTS];
    if (d->camera >= s.cameras.size()) {
        return 0;
    }
    static std::vector<const RdMeshData *> found; // (the game's thread's alone)
    found.resize(count);
    for (uint32_t i = 0; i < count; i++) {
        if (!(found[i] = mesh_by_id(meshes[i]))) {
            return 0;
        }
    }
    std::lock_guard<SlotsLock> gs(s.lock);
    uint32_t index = uint32_t(s.draws.size());
    s.draws.push_back(*d);
    s.draws.back().mesh_count = count;
    s.first_mesh.push_back(uint32_t(s.meshes.size()));
    s.meshes.insert(s.meshes.end(), found.begin(), found.end());
    rd_stats.draws++;
#ifndef __vita__
    if (draw_hash.on()) { // (KF4_ND_HASH)
        draw_hash.draw(*d, s.cameras[d->camera], found);
    }
#endif
    if (dump.file()) { // (KF4_ND_DUMP)
        for (uint32_t i = 0; i < count; i++) {
            if (!dump.written[meshes[i]]) {
                dump.written[meshes[i]] = true;
                dump_mesh(*by_id[meshes[i]]);
            }
        }
        fprintf(dump.f, "D %u %#x %u %u", d->kind, d->id[0], d->id[1], d->id[2]);
        for (int c = 0; c < 4; c++) {
            for (int r = 0; r < 4; r++) {
                fprintf(dump.f, " %.9g", d->model[c][r]);
            }
        }
        for (uint32_t i = 0; i < count; i++) {
            fprintf(dump.f, " %u", meshes[i]);
        }
        fprintf(dump.f, "\n");
    }
    drawn.fetch_add(1, std::memory_order_release);
    return (uint64_t(RD_ND_DRAW) << 56) | (uint64_t(serial) << 32) | index;
}

// A pass's words in a draw (rd_pass, rd_pass_of): its first twelve in colour, its data in the six
// matrices a capture keeps (model, parent, light_dir, light_col, point_pos, point_col), so that a capture
// carries passes as it carries draws (gs_capture_format.h's Kf4GsNdDraw)
static_assert(sizeof(RdPass) == (12 + 96) * 4, "RdPass is twelve words and its data");
static void pass_words(RdDraw &d, RdPass &p, bool to_draw) {
    uint32_t *head = reinterpret_cast<uint32_t *>(&p);
    float *parts[6] = {&d.model[0][0], &d.parent[0][0], &d.light_dir[0][0], &d.light_col[0][0], &d.point_pos[0][0],
                       &d.point_col[0][0]};
    if (to_draw) {
        memcpy(&d.colour[0][0], head, 12 * 4);
        for (int i = 0; i < 6; i++) {
            memcpy(parts[i], p.data + i * 16, 64);
        }
    } else {
        memcpy(head, &d.colour[0][0], 12 * 4);
        for (int i = 0; i < 6; i++) {
            memcpy(p.data + i * 16, parts[i], 64);
        }
    }
}

void rd_pass_of(const RdDraw &d, RdPass &p) {
    pass_words(const_cast<RdDraw &>(d), p, false);
}

extern "C" uint64_t rd_pass(const RdPass *p) {
    static uint32_t counted_serial = 0xFFFFFFFFu;
    static uint32_t counts[16];
    RdDraw d;
    memset(&d, 0, sizeof(d));
    d.kind = RD_KIND_PASS;
    d.program = RD_PROGRAM_PASS;
    pass_words(d, const_cast<RdPass &>(*p), true);
    std::lock_guard<SlotsLock> g(slots_lock);
    Slot &s = slots[serial % SLOTS];
    if (counted_serial != serial) {
        counted_serial = serial;
        memset(counts, 0, sizeof(counts));
    }
    // (its identity: the pass, its call site, and the call site's count in the frame)
    d.id[0] = p->pass;
    d.id[1] = p->site;
    d.id[2] = counts[p->site & 15]++;
    std::lock_guard<SlotsLock> gs(s.lock);
    if (s.cameras.empty()) {
        s.cameras.push_back(RdCamera{}); // (a pass has no camera; rd_fetch takes one all the same)
    }
    d.camera = 0;
    uint32_t index = uint32_t(s.draws.size());
    s.draws.push_back(d);
    s.first_mesh.push_back(uint32_t(s.meshes.size()));
    rd_stats.draws++;
    rd_stats.passes++;
    drawn.fetch_add(1, std::memory_order_release);
    return (uint64_t(RD_ND_DRAW) << 56) | (uint64_t(serial) << 32) | index;
}

bool rd_fetch(uint64_t value, RdDraw &draw, RdCamera &camera, std::vector<std::shared_ptr<const RdMeshData>> &meshes) {
    uint32_t want = uint32_t(value >> 32) & 0xFFFFFF, index = uint32_t(value);
    Slot &s = slots[want % SLOTS];
    std::lock_guard<SlotsLock> g(s.lock);
    if (s.serial != want || index >= s.draws.size()) {
        rd_stats.lost++;
        return false;
    }
    draw = s.draws[index];
    camera = s.cameras[draw.camera];
    meshes.clear();
    for (uint32_t m = 0; m < draw.mesh_count; m++) {
        meshes.push_back(s.meshes[s.first_mesh[index] + m]->shared_from_this());
    }
    return true;
}

bool rd_hold(uint64_t value, RdHeld &held) {
    uint32_t want = uint32_t(value >> 32) & 0xFFFFFF, index = uint32_t(value);
    Slot &s = slots[want % SLOTS];
    s.lock.lock();
    if (s.serial != want || index >= s.draws.size()) {
        rd_stats.lost++;
        s.lock.unlock();
        return false;
    }
    held.draw = &s.draws[index];
    held.camera = &s.cameras[held.draw->camera];
    held.meshes = s.meshes.data() + s.first_mesh[index];
    held.count = held.draw->mesh_count;
    held.slot = &s;
    return true;
}

void rd_release(RdHeld &held) {
    static_cast<Slot *>(held.slot)->lock.unlock();
    held = RdHeld();
}

// ---- Captures (render.h, gs_capture_format.h) -----------------------------------------------------
static_assert(sizeof(Kf4GsNdDraw) + sizeof(RdDraw::turn) == sizeof(RdDraw),
              "Kf4GsNdDraw is RdDraw's fields, in order, but the turns (after the mesh ids, for 0x280 only)");
static_assert(sizeof(Kf4GsNdCamera) == sizeof(RdCamera), "Kf4GsNdCamera is RdCamera's fields, in order");

namespace {

// (field by field: the file's layout is its own, whatever RdDraw becomes)
void draw_to_file(const RdDraw &d, Kf4GsNdDraw &f) {
    memset(&f, 0, sizeof(f));
    f.kind = d.kind;
    memcpy(f.id, d.id, sizeof(f.id));
    f.program = d.program;
    f.flags = d.flags;
    f.camera = d.camera;
    f.mesh_count = d.mesh_count;
    memcpy(f.model, d.model, sizeof(f.model));
    memcpy(f.parent, d.parent, sizeof(f.parent));
    memcpy(f.light_dir, d.light_dir, sizeof(f.light_dir));
    memcpy(f.light_col, d.light_col, sizeof(f.light_col));
    memcpy(f.fog, d.fog, sizeof(f.fog));
    f.fogcol = d.fogcol;
    f.point_count = d.point_count;
    memcpy(f.point_pos, d.point_pos, sizeof(f.point_pos));
    memcpy(f.point_col, d.point_col, sizeof(f.point_col));
    memcpy(f.colour, d.colour, sizeof(f.colour));
}

void draw_from_file(const Kf4GsNdDraw &f, RdDraw &d) {
    memset(&d, 0, sizeof(d));
    d.kind = f.kind;
    memcpy(d.id, f.id, sizeof(d.id));
    d.program = f.program;
    d.flags = f.flags;
    d.camera = f.camera;
    d.mesh_count = f.mesh_count;
    memcpy(d.model, f.model, sizeof(d.model));
    memcpy(d.parent, f.parent, sizeof(d.parent));
    memcpy(d.light_dir, f.light_dir, sizeof(d.light_dir));
    memcpy(d.light_col, f.light_col, sizeof(d.light_col));
    memcpy(d.fog, f.fog, sizeof(d.fog));
    d.fogcol = f.fogcol;
    d.point_count = f.point_count;
    memcpy(d.point_pos, f.point_pos, sizeof(d.point_pos));
    memcpy(d.point_col, f.point_col, sizeof(d.point_col));
    memcpy(d.colour, f.colour, sizeof(d.colour));
}

void camera_to_file(const RdCamera &c, Kf4GsNdCamera &f) {
    memcpy(f.world_screen, c.world_screen, sizeof(f.world_screen));
    memcpy(f.view, c.view, sizeof(f.view));
    memcpy(f.screen, c.screen, sizeof(f.screen));
    f.mode = c.mode;
    f.projection = c.projection;
}

void camera_from_file(const Kf4GsNdCamera &f, RdCamera &c) {
    memcpy(c.world_screen, f.world_screen, sizeof(c.world_screen));
    memcpy(c.view, f.view, sizeof(c.view));
    memcpy(c.screen, f.screen, sizeof(c.screen));
    c.mode = f.mode;
    c.projection = f.projection;
}

template <typename T> void append(std::vector<uint8_t> &body, const T &v) {
    const uint8_t *p = reinterpret_cast<const uint8_t *>(&v);
    body.insert(body.end(), p, p + sizeof(T));
}

// The capture's side (its thread: the DMA controller's)
struct CaptureState {
    bool fresh = true;   // rd_capture_begin: the next poll gives the frames the GS may not have met
    uint64_t drawn_seen = 0;
    uint32_t cursor = 0; // the oldest frame whose draws may still grow
    std::unordered_map<uint32_t, uint32_t> given; // frame serial: its draws given so far
    std::unordered_set<RdMesh> meshes_given;
    std::vector<uint8_t> body;
} capture;

void capture_frame(const Slot &s, RdCaptureEmit emit) {
    uint32_t &given = capture.given[s.serial];
    uint32_t count = uint32_t(s.draws.size());

    if (count <= given) {
        return;
    }
    // the meshes first: a reader has them when the draws name them
    for (uint32_t i = given; i < count; i++) {
        for (uint32_t m = 0; m < s.draws[i].mesh_count; m++) {
            const RdMeshData &mesh = *s.meshes[s.first_mesh[i] + m];
            if (capture.meshes_given.insert(mesh.id).second) {
                Kf4GsNdMesh head;
                head.id = mesh.id;
                head.key = mesh.key;
                head.qwords = uint32_t(mesh.block.size() / 16);
                head.format = mesh.format;
                emit(KF4GS_ND_MESH, &head, sizeof(head), mesh.block.data(), mesh.block.size());
            }
        }
    }
    Kf4GsNdDraws head;
    head.serial = s.serial;
    head.first = given;
    head.count = count - given;
    head.cameras = uint32_t(s.cameras.size());
    std::vector<uint8_t> &body = capture.body;
    body.clear();
    for (const RdCamera &c : s.cameras) {
        Kf4GsNdCamera f;
        camera_to_file(c, f);
        append(body, f);
    }
    for (uint32_t i = given; i < count; i++) {
        Kf4GsNdDraw f;
        draw_to_file(s.draws[i], f);
        append(body, f);
        for (uint32_t m = 0; m < s.draws[i].mesh_count; m++) {
            append(body, uint32_t(s.meshes[s.first_mesh[i] + m]->id));
        }
        if (s.draws[i].program == 0x280) {
            append(body, s.draws[i].turn); // (gs_capture_format.h: only a 0x280 draw's)
        }
    }
    emit(KF4GS_ND_DRAWS, &head, sizeof(head), body.data(), body.size());
    given = count;
}

// The replay's side (kf4-gsreplay's thread): the capture's meshes by its ids
std::unordered_map<uint32_t, std::shared_ptr<const RdMeshData>> replay_meshes;
// (the slots name a replay's meshes by address too: one that leaves replay_meshes is kept through the replay it was in
// and the one after)
std::vector<std::shared_ptr<const RdMeshData>> replay_retired, replay_retired_before;

} // namespace

RdReplayStats rd_replay_stats;

extern "C" void rd_capture_begin(void) {
    capture.fresh = true;
    capture.given.clear();
    capture.meshes_given.clear();
}

extern "C" void rd_capture_poll(RdCaptureEmit emit) {
    uint64_t n = drawn.load(std::memory_order_acquire);
    if (!capture.fresh && n == capture.drawn_seen) {
        return;
    }
    std::lock_guard<SlotsLock> g(slots_lock);
    uint32_t now = serial;
    if (capture.fresh) {
        // what the chain on its way to the GS can still name: the frames from the consumer's last mark
        // on (it is behind the DMA), or the last few when there is no consumer
        uint32_t back = consumer.load() ? ((now - consumer_frame.load()) & 0xFFFFFF) : 3;
        back = std::min(back, SLOTS - 2);
        capture.cursor = (now - back) & 0xFFFFFF;
        capture.fresh = false;
    }
    capture.drawn_seen = n;
    for (uint32_t s = capture.cursor;; s = (s + 1) & 0xFFFFFF) {
        const Slot &slot = slots[s % SLOTS];
        if (slot.serial == s) {
            capture_frame(slot, emit);
        }
        if (s == now) {
            break;
        }
    }
    capture.cursor = now; // (rd_draw adds to the newest frame only)
}

extern "C" void rd_replay_reset(void) {
    replay_retired_before = std::move(replay_retired);
    replay_retired.clear();
    for (const auto &m : replay_meshes) {
        replay_retired.push_back(m.second);
    }
    replay_meshes.clear();
    memset(&rd_replay_stats, 0, sizeof(rd_replay_stats));
}

extern "C" int rd_replay_record(uint32_t type, const void *data, size_t size) {
    const uint8_t *p = static_cast<const uint8_t *>(data);
    if (type == KF4GS_ND_MESH) {
        Kf4GsNdMesh head;
        if (size < sizeof(head)) {
            return -1;
        }
        memcpy(&head, p, sizeof(head));
        if (size - sizeof(head) < size_t(head.qwords) * 16) {
            return -1;
        }
        auto mesh = std::make_shared<RdMeshData>();
        mesh->id = head.id;
        mesh->key = head.key;
        mesh->gen = 0;
        mesh->format = head.format;
        mesh->block.assign(p + sizeof(head), p + sizeof(head) + size_t(head.qwords) * 16);
        rd_replay_stats.meshes++;
        // (parsed again: this build's parser decides, as it would in the game)
        bool known = head.format == RD_VF_PACKED16 || head.format == RD_VF_FLOAT_SKIN || head.format == RD_VF_GS_STRIP ||
                     head.format == RD_VF_SILHOUETTE;
        if (!known || !parse_block(mesh->block.data(), head.qwords, *mesh, RdVertexFormat(head.format))) {
            rd_replay_stats.meshes_refused++;
            fprintf(stderr, "native draw: the capture's block %#x (%u qwords) is refused: %s\n", head.key, head.qwords,
                    !known ? "not a vertex format the parser knows" : why_refused);
            if (auto it = replay_meshes.find(head.id); it != replay_meshes.end()) {
                replay_retired.push_back(it->second);
                replay_meshes.erase(it);
            }
            return 1;
        }
        if (auto it = replay_meshes.find(head.id); it != replay_meshes.end()) {
            replay_retired.push_back(it->second);
        }
        replay_meshes[head.id] = mesh;
        return 1;
    }
    if (type != KF4GS_ND_DRAWS) {
        return 0;
    }
    Kf4GsNdDraws head;
    if (size < sizeof(head)) {
        return -1;
    }
    memcpy(&head, p, sizeof(head));
    size_t at = sizeof(head);
    if ((size - at) / sizeof(Kf4GsNdCamera) < head.cameras) {
        return -1;
    }
    std::lock_guard<SlotsLock> g(slots_lock);
    Slot &s = slots[head.serial % SLOTS];
    std::lock_guard<SlotsLock> gs(s.lock);
    if (s.serial != head.serial || head.first == 0) {
        s.serial = head.serial;
        s.draws.clear();
        s.first_mesh.clear();
        s.meshes.clear();
    }
    s.cameras.clear();
    for (uint32_t i = 0; i < head.cameras; i++, at += sizeof(Kf4GsNdCamera)) {
        Kf4GsNdCamera f;
        RdCamera c;
        memcpy(&f, p + at, sizeof(f));
        memset(&c, 0, sizeof(c));
        camera_from_file(f, c);
        s.cameras.push_back(c);
    }
    if (s.cameras.empty()) {
        s.cameras.push_back(RdCamera{}); // (a draw left out still names one)
    }
    // the frame's draws from first on are these (one the capture did not give before them: left out)
    if (s.draws.size() > head.first) {
        s.meshes.resize(s.first_mesh[head.first]);
        s.draws.resize(head.first);
        s.first_mesh.resize(head.first);
    }
    RdDraw none; // (a draw left out: the renderer counts it as of a program it does not draw)
    memset(&none, 0, sizeof(none));
    none.program = 0xFFFFFFFFu;
    while (s.draws.size() < head.first) {
        s.draws.push_back(none);
        s.first_mesh.push_back(uint32_t(s.meshes.size()));
        rd_replay_stats.draws_dropped++;
    }
    for (uint32_t i = 0; i < head.count; i++) {
        Kf4GsNdDraw f;
        RdDraw d;
        if (size - at < sizeof(f)) {
            return -1;
        }
        memcpy(&f, p + at, sizeof(f));
        at += sizeof(f);
        draw_from_file(f, d);
        if ((size - at) / 4 < d.mesh_count) {
            return -1;
        }
        bool ok = d.camera < s.cameras.size();
        size_t first_mesh = s.meshes.size();
        for (uint32_t m = 0; m < d.mesh_count; m++, at += 4) {
            uint32_t id;
            memcpy(&id, p + at, 4);
            auto it = replay_meshes.find(id);
            if (it == replay_meshes.end()) {
                ok = false;
            } else if (ok) {
                s.meshes.push_back(it->second.get());
            }
        }
        if (d.program == 0x280) {
            if (size - at < sizeof(d.turn)) {
                return -1;
            }
            memcpy(d.turn, p + at, sizeof(d.turn));
            at += sizeof(d.turn);
        }
        if (!ok) {
            s.meshes.resize(first_mesh); // (drawn as nothing: the frame's indices stay the capture's)
            d = none;
            rd_replay_stats.draws_dropped++;
        } else {
            rd_replay_stats.draws++;
        }
        s.first_mesh.push_back(uint32_t(first_mesh));
        s.draws.push_back(d);
    }
    return 1;
}

// ---- Skinned parts' boxes, for creatures out of view ----------------------------------------------------------------
// Most of the creatures the game sends are out of the camera's view: of a walk in the Heart of the Forest, 231 thousand
// of the water reflection's 269 thousand draws were creatures' parts, 63% of them thrown away by the renderer's
// out-of-view test, after the game had built them and sent each model's textures again. The renderer knows each
// skinned part's box (its points in its matrices' spaces, which no pose changes); it leaves them here, by the part's
// meshes, with the window it draws each camera into, and the game's thread asks before a creature is sent
// (game/native_draw/nd_entities.c, NativeDraw_SkinnedOutOfView).
namespace {
struct SkinBox {
    uint64_t hash = 0;
    uint32_t count = 0, sets = 0;
    float box[2][6] = {};
    float w = 0.0f;
    uint32_t when = 0; // (the put it is of)
};
// (Eight places for each hash. With one, of the 150 parts of the creatures about some two always fell on one place, the
// one put first was never known again, and its creature was sent every frame, seen or not: 1 to 3 ms of the drawing
// thread's time a frame, by the numbers the meshes happened to have)
constexpr uint32_t SKIN_BOXES = 4096, SKIN_BOX_WAYS = 8; // (powers of two)
uint32_t skin_box_puts = 0;
SkinBox skin_boxes[SKIN_BOXES];
std::mutex skin_boxes_lock;
std::atomic<uint32_t> window_bits[2][4];
std::atomic<int> window_known[2];

uint64_t skin_box_hash(const RdMesh *meshes, uint32_t count) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ count;
    for (uint32_t i = 0; i < count; i++) {
        h = (h ^ meshes[i]) * 0x100000001B3ull;
        h ^= h >> 29;
    }
    return h ? h : 1u;
}
SkinBox *skin_box_set(uint64_t h) {
    return &skin_boxes[(h >> 20 ^ h) & (SKIN_BOXES - 1) & ~(SKIN_BOX_WAYS - 1)];
}
} // namespace

extern "C" void rd_skin_box_put(const RdMesh *meshes, uint32_t count, uint32_t sets, const float box[2][6], float w) {
    const uint64_t h = skin_box_hash(meshes, count);
    std::lock_guard<std::mutex> lock(skin_boxes_lock);
    SkinBox *const set = skin_box_set(h), *into = set;
    for (uint32_t i = 0; i < SKIN_BOX_WAYS; i++) {
        if (set[i].hash == h || set[i].hash == 0) {
            into = &set[i];
            break;
        }
        if (skin_box_puts - set[i].when > skin_box_puts - into->when) {
            into = &set[i];
        }
    }
    SkinBox &b = *into;
    b.when = ++skin_box_puts;
    b.hash = h;
    b.count = count;
    b.sets = sets;
    memcpy(b.box, box, sizeof(b.box));
    b.w = w;
}

#ifndef __vita__
// KF4_ND_BOXES=1 (debug only, not on a Vita): the boxes and the window a Vita's renderer would have given, worked out here
// when first asked for, so that the test of the creatures out of view runs with nothing drawn (--headless --native-draw
// on). As vita_gs.cpp's make_skin_list and publish_window have them; the window is the 640 by 448 picture's.
static bool boxes_here() {
    static const bool on = getenv("KF4_ND_BOXES") && atoi(getenv("KF4_ND_BOXES")) != 0;
    return on;
}
static void skin_box_work_out(const RdMesh *meshes, uint32_t count) {
    float box[2][6] = {};
    float w = 0.0f;
    uint32_t sets = 0;
    for (uint32_t i = 0; i < count; i++) {
        const RdMeshData *m = mesh_by_id(meshes[i]);
        if (m && m->format == RD_VF_SILHOUETTE) { // (a shadow's: vita_gs.cpp's make_list)
            for (const RdBatch &b : m->batches) {
                for (uint32_t j = 0; j < b.count; j++) {
                    int32_t room[16];
                    const int32_t *v = m->vertices.words(size_t(b.first + j) * 16, 16, room);
                    for (int k = 0; k < 3; k++) {
                        box[0][k] = sets ? std::min(box[0][k], float(v[k])) : float(v[k]);
                        box[0][k + 3] = sets ? std::max(box[0][k + 3], float(v[k])) : float(v[k]);
                    }
                    w = sets ? w : float(v[3]);
                    sets = 1;
                    if (float(v[3]) != w || !(w > 0.0f)) {
                        return;
                    }
                }
            }
            continue;
        }
        if (!m || m->format != RD_VF_FLOAT_SKIN) {
            return;
        }
        for (const RdBatch &b : m->batches) {
            std::vector<std::array<float, 5>> points;
            bool nothing = true;
            for (uint8_t t : b.triangles) {
                int32_t room[32];
                const int32_t *v = m->vertices.words(size_t(b.first + t) * 20, 20, room);
                std::array<float, 5> o;
                memcpy(o.data(), v, 16);
                o[4] = (uint32_t(v[11]) & 0xFFFF) != 0 ? 1.0f : 0.0f;
                nothing = nothing && o[0] == 0.0f && o[1] == 0.0f && o[2] == 0.0f && o[3] == 0.0f;
                points.push_back(o);
            }
            for (const auto &o : points) {
                if (nothing) {
                    break;
                }
                const int set = o[4] != 0.0f;
                for (int k = 0; k < 3; k++) {
                    box[set][k] = sets & (1u << set) ? std::min(box[set][k], o[k]) : o[k];
                    box[set][k + 3] = sets & (1u << set) ? std::max(box[set][k + 3], o[k]) : o[k];
                }
                sets |= 1u << set;
                w = w == 0.0f ? o[3] : w;
                if (o[3] != w || !(o[3] > 0.0f)) {
                    return; // (no box says where they are)
                }
            }
        }
    }
    for (int set = 0; set < 2; set++) {
        for (int k = 0; k < 3; k++) {
            const float least = box[set][k], most = box[set][k + 3];
            box[set][k] = (least + most) * 0.5f;
            box[set][k + 3] = (most - least) * 0.5f;
        }
    }
    if (sets) {
        rd_skin_box_put(meshes, count, sets, box, w);
    }
}
#endif

static uint32_t skin_box_known(const RdMesh *meshes, uint32_t count, float box[2][6], float *w) {
    const uint64_t h = skin_box_hash(meshes, count);
    // (the boxes this thread, the game's, was given before: it asks for those of some thousand parts a frame. No lock, one
    // place to look. A set of meshes has one box for good, and a mesh's number is never another's)
    static SkinBox given[1024];
    SkinBox &own = given[(h >> 20 ^ h) & 1023];
    if (own.hash == h && own.count == count) {
        memcpy(box, own.box, sizeof(own.box));
        *w = own.w;
        return own.sets;
    }
    std::lock_guard<std::mutex> lock(skin_boxes_lock);
    const SkinBox *const set = skin_box_set(h);
    for (uint32_t i = 0; i < SKIN_BOX_WAYS; i++) {
        const SkinBox &b = set[i];
        if (b.hash == h && b.count == count) {
            own = b;
            memcpy(box, b.box, sizeof(b.box));
            *w = b.w;
            return b.sets;
        }
    }
    return 0;
}

extern "C" uint32_t rd_skin_box_get(const RdMesh *meshes, uint32_t count, float box[2][6], float *w) {
    uint32_t sets = skin_box_known(meshes, count, box, w);
#ifndef __vita__
    if (sets == 0 && boxes_here()) {
        skin_box_work_out(meshes, count);
        sets = skin_box_known(meshes, count, box, w);
    }
#endif
    return sets;
}

extern "C" void rd_view_window_put(uint32_t mode, const float window[4]) {
    if (mode > 1) {
        return;
    }
    for (int i = 0; i < 4; i++) {
        uint32_t bits;
        memcpy(&bits, &window[i], 4);
        window_bits[mode][i].store(bits, std::memory_order_relaxed);
    }
    window_known[mode].store(1, std::memory_order_release);
}

extern "C" int rd_view_window_get(uint32_t mode, float window[4]) {
#ifndef __vita__
    if (mode <= 1 && boxes_here()) { // (KF4_ND_BOXES)
        window[0] = 1726.0f;
        window[1] = 1822.0f;
        window[2] = 2370.0f;
        window[3] = 2274.0f;
        return 1;
    }
#endif
    if (mode > 1 || !window_known[mode].load(std::memory_order_acquire)) {
        return 0;
    }
    for (int i = 0; i < 4; i++) {
        const uint32_t bits = window_bits[mode][i].load(std::memory_order_relaxed);
        memcpy(&window[i], &bits, 4);
    }
    return 1;
}
