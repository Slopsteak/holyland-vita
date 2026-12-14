/* VIF1, the interface in front of VU1: it reads the VIF codes in what DMA channel 1 sends, unpacks
   data into VU1's memory, uploads microprograms, starts VU1 (port/platform/vu1.c), and passes GIF
   packets straight on to the GS (DIRECT, PATH2). VU1's XGKICK sends a GIF packet from its memory
   (PATH1).

   The words come in as DMA delivers them (port/platform/dmac.c): a command and its data may be
   split across DMA tags, so this is fed a word at a time and keeps a command's data until it is all
   there. VU1 runs to its end inside MSCAL, so VIF1 never waits for it.

   Only the DMA controller's thread calls in here. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "port/debug.h"
#include "port/gs_capture_format.h"
#include "port/host.h"

#include "port/platform.h"
#include "port/savestate.h"
#include "port/stage.h"

/* (port_interp_packets(): the pictures between made from the packets, which number VU1's batches) */
#ifdef __vita__
#define INTERP_PACKETS 0
#else
#define INTERP_PACKETS (port_options.frame_rate > 30)
#endif

#define VU1_QWORDS 1024

static struct {
    uint32_t cl, wl;         /* STCYCL */
    uint32_t mode;           /* STMOD */
    uint32_t mask;           /* STMASK */
    uint32_t row[4], col[4]; /* STROW, STCOL */
    uint32_t base, ofst, tops, itops, top, itop;
    int dbf;
    int mskpath3;
    uint32_t mark;

    /* the command being read */
    uint32_t code;
    uint32_t need;  /* data words the command takes */
    uint32_t have;  /* data words so far */
    int active;
} vif;

/* the data of the command being read: at most an UNPACK of 256 V4-32 vectors, or 65536 qwords of
   DIRECT, which are passed on as they come */
static uint32_t pending[256 * 4 + 4];

void port_vif1_reset(void) {
    memset(&vif, 0, sizeof(vif));
}

/* ---- PATH1: XGKICK ----------------------------------------------------------------------------- */
static uint8_t path1_buffer[VU1_QWORDS * 16 * 2];

size_t port_gif_path1_read(uint32_t address, uint8_t *out) {
    uint8_t *vu_data = port_vu1_data();
    uint32_t qwords = 0;
    int eop = 0;

    address &= VU1_QWORDS - 1;
    while (!eop && qwords < VU1_QWORDS * 2) {
        uint64_t tag;
        uint32_t nloop, flg, nreg, size, n;

        memcpy(&tag, vu_data + ((address + qwords) & (VU1_QWORDS - 1)) * 16, 8);
        nloop = (uint32_t)(tag & 0x7FFF);
        eop = (int)((tag >> 15) & 1);
        flg = (uint32_t)((tag >> 58) & 3);
        nreg = (uint32_t)((tag >> 60) & 15);
        if (nreg == 0) {
            nreg = 16;
        }
        if (flg == 0) {
            size = nloop * nreg;
        } else if (flg == 1) {
            size = (nloop * nreg + 1) / 2;
        } else {
            size = nloop;
        }
        for (n = 0; n <= size && qwords < VU1_QWORDS * 2; n++, qwords++) {
            memcpy(out + qwords * 16, vu_data + ((address + qwords) & (VU1_QWORDS - 1)) * 16, 16);
        }
    }
    return (size_t)qwords * 16;
}

void port_gif_path1_kick(uint32_t address) {
    size_t bytes = port_gif_path1_read(address, path1_buffer);

    if (port_options.stats) {
        uint64_t hash = port_stats.path1_hash;
        size_t n;

        for (n = 0; n < bytes / 8; n++) {
            uint64_t word;

            memcpy(&word, path1_buffer + n * 8, 8);
            hash = (hash ^ word) * 0x100000001B3ull; /* FNV-1a's prime, a word at a time */
        }
        port_stats.path1_hash = hash;
    }
    port_gs_gif(1, path1_buffer, bytes);
}

void port_gif_path1_registers(const void *packet, size_t bytes) {
    if (port_options.stats) {
        uint64_t hash = port_stats.path1_hash;
        size_t n;

        for (n = 0; n < bytes / 8; n++) {
            uint64_t word;

            memcpy(&word, (const uint8_t *)packet + n * 8, 8);
            hash = (hash ^ word) * 0x100000001B3ull;
        }
        port_stats.path1_hash = hash;
    }
    port_gs_registers(packet, bytes);
}

/* ---- UNPACK ------------------------------------------------------------------------------------ */
static uint32_t unpack_vectors_read(uint32_t num) {
    if (vif.cl >= vif.wl) {
        return num;
    }
    /* filling: only cl of every wl qwords take data */
    return vif.cl * (num / vif.wl) + (num % vif.wl > vif.cl ? vif.cl : num % vif.wl);
}

static uint32_t unpack_bits(uint32_t cmd) {
    uint32_t vn = (cmd >> 2) & 3, vl = cmd & 3;

    if (vl == 3) {
        return 16; /* V4-5 */
    }
    return (vn + 1) * (32u >> vl);
}

static uint32_t element(const uint8_t *bytes, uint32_t index, uint32_t vl, int usn) {
    switch (vl) {
    case 0: {
        uint32_t v;
        memcpy(&v, bytes + index * 4, 4);
        return v;
    }
    case 1: {
        uint16_t v;
        memcpy(&v, bytes + index * 2, 2);
        return usn ? v : (uint32_t)(int32_t)(int16_t)v;
    }
    default: {
        uint8_t v = bytes[index];
        return usn ? v : (uint32_t)(int32_t)(int8_t)v;
    }
    }
}

/* --frame-rate 60 (port/platform/frame_interp.c): what a VU1 run drew, told apart from frame to frame
   by what its batch is: a hash of the qwords unpacked at 0x80 and above (the batches; the matrices and
   lights are below) since the run before, and a count of the runs */
uint64_t port_vif1_run_key;
uint32_t port_vif1_run_serial;
static uint64_t batch_hash = 0xCBF29CE484222325ull;

static void do_unpack(void) {
    uint32_t cmd = (vif.code >> 24) & 0x7F;
    uint32_t num = (vif.code >> 16) & 0xFF;
    uint32_t vn = (cmd >> 2) & 3, vl = cmd & 3;
    int masked = (cmd & 0x10) != 0;
    int usn = (vif.code >> 14) & 1;
    uint32_t address = vif.code & 0x3FF;
    const uint8_t *bytes = (const uint8_t *)pending;
    uint8_t *vu_data = port_vu1_data();
    uint32_t written, read = 0, vectors, block = 0, in_block = 0;
    uint32_t cl = vif.cl, wl = vif.wl;
    int hashing;

    if (num == 0) {
        num = 256;
    }
    if ((vif.code >> 15) & 1) {
        address += vif.tops;
    }
    if (wl == 0) {
        PORT_TODO("VIF1 UNPACK with WL 0");
        return;
    }
    hashing = INTERP_PACKETS && (address & (VU1_QWORDS - 1)) >= 0x80;
    /* Whole quadwords as they are (V4-32, no mask, no mode, every quadword written in turn): a copy. Nearly all of
       the game's are, and the loop below divides twice a quadword, which a CPU without a divide instruction (a
       Vita's) does in a library call: a model's fixed block of 28 quadwords took it about 10 us. */
    if (vn == 3 && vl == 0 && !masked && vif.mode != 1 && vif.mode != 2 && cl == wl && !hashing) {
        uint32_t first = address & (VU1_QWORDS - 1);

        if (first + num <= VU1_QWORDS) {
            memcpy(vu_data + first * 16, bytes, (size_t)num * 16);
        } else {
            for (written = 0; written < num; written++) {
                memcpy(vu_data + ((address + written) & (VU1_QWORDS - 1)) * 16, bytes + written * 16, 16);
            }
        }
        return;
    }
    vectors = unpack_vectors_read(num);
    for (written = 0; written < num; written++, in_block++) {
        uint32_t qaddr;
        uint32_t *dest;
        uint32_t row_index;
        int has_data;
        uint32_t value[4];
        int f;

        if (in_block == wl) { /* (written / wl and written % wl, counted) */
            in_block = 0;
            block++;
        }
        qaddr = cl >= wl ? address + block * cl + in_block : address + written;
        dest = (uint32_t *)(vu_data + (qaddr & (VU1_QWORDS - 1)) * 16);
        row_index = in_block < 3 ? in_block : 3;
        has_data = cl >= wl || in_block < cl;

        /* Filling (CL < WL): the qwords past CL in each cycle take no data of their own. They are
           written as if they unpacked the next vector, without using it up, masks and mode as usual
           (PCSX2's model); past the last vector, as if it were zeros. */
        if (has_data || read < vectors) {
            uint32_t i = has_data ? read++ : read;

            if (vl == 3) {
                uint16_t v;

                memcpy(&v, bytes + i * 2, 2);
                value[0] = (uint32_t)(v & 0x1F) << 3;
                value[1] = (uint32_t)((v >> 5) & 0x1F) << 3;
                value[2] = (uint32_t)((v >> 10) & 0x1F) << 3;
                value[3] = (uint32_t)((v >> 15) & 1) << 7;
            } else if (vn == 0) {
                value[0] = value[1] = value[2] = value[3] = element(bytes, i, vl, usn);
            } else if (vn == 1) {
                value[0] = value[2] = element(bytes, i * 2, vl, usn);
                value[1] = value[3] = element(bytes, i * 2 + 1, vl, usn);
            } else if (vn == 2) {
                /* V3: w takes the element after the vector, as the hardware does */
                value[0] = element(bytes, i * 3, vl, usn);
                value[1] = element(bytes, i * 3 + 1, vl, usn);
                value[2] = element(bytes, i * 3 + 2, vl, usn);
                value[3] = element(bytes, i * 3 + 3, vl, usn);
            } else {
                value[0] = element(bytes, i * 4, vl, usn);
                value[1] = element(bytes, i * 4 + 1, vl, usn);
                value[2] = element(bytes, i * 4 + 2, vl, usn);
                value[3] = element(bytes, i * 4 + 3, vl, usn);
            }
        } else {
            value[0] = value[1] = value[2] = value[3] = 0;
        }
        for (f = 0; f < 4; f++) {
            uint32_t m = masked ? (vif.mask >> (row_index * 8 + f * 2)) & 3 : 0;

            switch (m) {
            case 0:
                if (vif.mode == 1) {
                    dest[f] = value[f] + vif.row[f];
                } else if (vif.mode == 2) {
                    vif.row[f] += value[f];
                    dest[f] = vif.row[f];
                } else {
                    dest[f] = value[f];
                }
                break;
            case 1:
                dest[f] = vif.row[f];
                break;
            case 2:
                dest[f] = vif.col[row_index];
                break;
            default:
                break; /* write-protected */
            }
        }
        if (hashing) {
            for (f = 0; f < 4; f++) {
                batch_hash = (batch_hash ^ dest[f]) * 0x100000001B3ull;
            }
        }
    }
}

/* ---- Commands ------------------------------------------------------------------------------- */
static void start_vu1(int cont) {
    if (port_gs_capture_recording) {
        port_gs_capture_vu1_run(cont ? KF4GS_MSCNT : vif.code & 0xFFFF, vif.tops, vif.itops);
    }
    port_vif1_run_key = batch_hash;
    port_vif1_run_serial++;
    batch_hash = 0xCBF29CE484222325ull;
    vif.top = vif.tops;
    vif.itop = vif.itops;
    if (vif.dbf) {
        vif.dbf = 0;
        vif.tops = vif.base;
    } else {
        vif.dbf = 1;
        vif.tops = (vif.base + vif.ofst) & 0x3FF;
    }
    {
        PORT_STAGE_IN(ST_VU1);

        if (cont) {
            port_vu1_continue(vif.top, vif.itop);
        } else {
            port_vu1_start(vif.code & 0xFFFF, vif.top, vif.itop);
        }
        PORT_STAGE_OUT();
    }
}

/* Starts a command; 1 if it takes data words. */
static int begin(uint32_t code) {
    uint32_t cmd = (code >> 24) & 0x7F;
    uint32_t num = (code >> 16) & 0xFF;
    uint32_t imm = code & 0xFFFF;

    vif.code = code;
    vif.have = 0;
    if (cmd >= 0x60) {
        uint32_t n = num ? num : 256;
        uint32_t bits = unpack_vectors_read(n) * unpack_bits(cmd);

        vif.need = (bits + 31) / 32;
        return vif.need != 0;
    }
    switch (cmd) {
    case 0x00: /* NOP */
        return 0;
    case 0x01: /* STCYCL */
        vif.cl = imm & 0xFF;
        vif.wl = (imm >> 8) & 0xFF;
        return 0;
    case 0x02: /* OFFSET */
        vif.ofst = imm & 0x3FF;
        vif.dbf = 0;
        vif.tops = vif.base;
        return 0;
    case 0x03: /* BASE */
        vif.base = imm & 0x3FF;
        return 0;
    case 0x04: /* ITOP */
        vif.itops = imm & 0x3FF;
        return 0;
    case 0x05: /* STMOD */
        vif.mode = imm & 3;
        return 0;
    case 0x06: /* MSKPATH3 */
        vif.mskpath3 = (imm >> 15) & 1;
        if (!vif.mskpath3) {
            port_gif_path3_poll();
        }
        return 0;
    case 0x07: /* MARK */
        vif.mark = imm;
        return 0;
    case 0x10: /* FLUSHE */
    case 0x11: /* FLUSH */
    case 0x13: /* FLUSHA */
        return 0;
    case 0x14: /* MSCAL */
    case 0x15: /* MSCALF */
        start_vu1(0);
        return 0;
    case 0x17: /* MSCNT */
        start_vu1(1);
        return 0;
    case 0x20: /* STMASK */
        vif.need = 1;
        return 1;
    case 0x30: /* STROW */
    case 0x31: /* STCOL */
        vif.need = 4;
        return 1;
    case 0x4A: /* MPG */
        vif.need = (num ? num : 256) * 2;
        return 1;
    case 0x50: /* DIRECT */
    case 0x51: /* DIRECTHL */
        /* DIRECTHL waits while PATH3 is in the middle of an IMAGE packet; here PATH3's transfers go
           whole, between VIF codes (port/platform/dmac.c), so it never has to */
        vif.need = (imm ? imm : 0x10000) * 4;
        return 1;
    }
    PORT_TODO("VIF1: a VIF code it does not know");
    return 0;
}

static void finish(void) {
    uint32_t cmd = (vif.code >> 24) & 0x7F;

    if (cmd >= 0x60) {
        do_unpack();
        return;
    }
    switch (cmd) {
    case 0x20:
        vif.mask = pending[0];
        break;
    case 0x30:
        memcpy(vif.row, pending, 16);
        break;
    case 0x31:
        memcpy(vif.col, pending, 16);
        break;
    case 0x4A: {
        uint32_t address = (vif.code & 0xFFFF) * 8;
        uint32_t bytes = vif.need * 4;
        uint8_t *micro = port_vu1_micro();
        uint32_t n;

        for (n = 0; n < bytes; n++) {
            micro[(address + n) & 0x3FFF] = ((const uint8_t *)pending)[n];
        }
        port_vu1_micro_written();
        break;
    }
    }
}

/* A register packet of the game's, whole in one feed (Packet_EndGsRegisters: three NOPs, an UNPACK of a GIF tag and
   its A+D registers at TOPS, three NOPs, MSCALF 0x276, three NOPs, FLUSHA): some hundreds a frame, every native
   draw's mark among them, each of which went word by word through the codes, into VU1's memory, through a VU1 run
   that kicks it, out of VU1's memory again and through the GIF's walk, 10 us on a Vita. Here it is taken at once.
   VIF1 and VU1 are left as the long way leaves them (the packet in VU1's memory at TOPS, the buffers turned over, the
   run counted, VU1's registers and cycles); the GS is handed the packet from where it is. 0: not one, or something
   wants to see the long way (a capture, --vu1 check or interp, the hash of a run's batch); nothing is changed then.
   KF4_REGISTER_PACKETS=0 turns it off. */
uint64_t port_vif1_register_packets;

static int register_packet(const uint32_t *words, size_t count) {
    static int wanted = -1;
    uint32_t n, first;
    const uint32_t *tail;
    uint64_t tag[2];

    if (count < 20 || count > 19 * 4 || (words[0] | words[1] | words[2]) != 0 || (words[3] & 0xFF00FFFFu) != 0x6C00C000u) {
        return 0;
    }
    n = (words[3] >> 16) & 0xFF; /* the tag and its registers: 2 to 16 qwords */
    if (n < 2 || n > 16 || count != (size_t)(n + 3) * 4) {
        return 0;
    }
    tail = words + 4 + n * 4;
    if ((tail[0] | tail[1] | tail[2] | tail[4] | tail[5] | tail[6]) != 0 || tail[3] != 0x15000276u || tail[7] != 0x13000000u) {
        return 0;
    }
    /* one PACKED tag with EOP and no PRE, a loop of n - 1 registers, each A+D */
    memcpy(tag, words + 4, 16);
    if (tag[0] != (0x8001u | (uint64_t)(n - 1) << 60) || tag[1] != (0xEEEEEEEEEEEEEEEEull >> (64 - 4 * (n - 1)))) {
        return 0;
    }
    if (wanted < 0) {
        const char *value = getenv("KF4_REGISTER_PACKETS");

        wanted = !(value != NULL && value[0] == '0');
    }
    /* (the unpack a copy, as do_unpack has it) */
    first = vif.tops & (VU1_QWORDS - 1);
    if (!wanted || vif.active || port_gs_capture_recording || vif.cl != vif.wl || vif.wl == 0 || vif.mode == 1 || vif.mode == 2 ||
        (INTERP_PACKETS && first >= 0x80) || first + n > VU1_QWORDS || !port_vu1_kick_ready()) {
        return 0;
    }
    memcpy(port_vu1_data() + first * 16, words + 4, (size_t)n * 16);
    vif.need = n * 4;
    /* MSCALF (start_vu1) */
    port_vif1_run_key = batch_hash;
    port_vif1_run_serial++;
    batch_hash = 0xCBF29CE484222325ull;
    vif.top = vif.tops;
    vif.itop = vif.itops;
    if (vif.dbf) {
        vif.dbf = 0;
        vif.tops = vif.base;
    } else {
        vif.dbf = 1;
        vif.tops = (vif.base + vif.ofst) & 0x3FF;
    }
    {
        PORT_STAGE_IN(ST_VU1);

        port_vu1_kick_packet(vif.top, words + 4, (size_t)n * 16);
        PORT_STAGE_OUT();
    }
    vif.code = 0x13000000u; /* FLUSHA, the last code */
    vif.have = 0;
    port_vif1_register_packets++;
    return 1;
}

void port_vif1_feed(const uint32_t *words, size_t count) {
    size_t i = 0;
    PORT_STAGE_IN(ST_VIF1);

    if (register_packet(words, count)) {
        PORT_STAGE_OUT();
        return;
    }
    if (port_gs_capture_recording) {
        port_gs_capture_vif1(words, count);
    }

    while (i < count) {
        if (!vif.active) {
            uint32_t code = words[i++];

            /* (NOP, as begin() takes it: a model's packets pad every UNPACK to its quadword with them, ten thousand a
               frame in a full map) */
            if ((code & 0x7F000000u) == 0) {
                vif.code = code;
                vif.have = 0;
                continue;
            }
            if (begin(code)) {
                vif.active = 1;
            }
            continue;
        }
        {
            uint32_t cmd = (vif.code >> 24) & 0x7F;
            size_t take = vif.need - vif.have;

            if (take > count - i) {
                take = count - i;
            }
            if (cmd == 0x50 || cmd == 0x51) {
                /* DIRECT goes on to the GS as it comes, in whole quadwords */
                size_t sent = 0;

                while (sent < take) {
                    size_t chunk = take - sent;
                    uint32_t fill = vif.have % 4;

                    if (fill != 0 || chunk < 4) {
                        /* a quadword split across DMA tags: gather it */
                        size_t room = 4 - fill;
                        size_t n = chunk < room ? chunk : room;

                        memcpy(pending + fill, words + i + sent, n * 4);
                        vif.have += (uint32_t)n;
                        sent += n;
                        if (vif.have % 4 == 0) {
                            port_gs_gif(2, pending, 16);
                        }
                        continue;
                    }
                    /* (all of it at once: an IMAGE tag whose data is whole in a feed from EE RAM is a known upload's,
                       port/gs/shared/known_uploads.h) */
                    chunk &= ~(size_t)3;
                    port_gs_gif(2, words + i + sent, chunk * 4);
                    vif.have += (uint32_t)chunk;
                    sent += chunk;
                }
                i += take;
            } else {
                memcpy(pending + vif.have, words + i, take * 4);
                vif.have += (uint32_t)take;
                i += take;
            }
            if (vif.have == vif.need) {
                vif.active = 0;
                if (cmd != 0x50 && cmd != 0x51) {
                    finish();
                }
            }
        }
    }
    PORT_STAGE_OUT();
}

int port_vif1_path3_masked(void) {
    return vif.mskpath3;
}

/* ---- The debugging tools (port/debug/gs_capture.c, tools/gsreplay): the registers, in the capture
   file's layout; 0 when a command is half read (then they cannot be taken) -------------------- */
int port_vif1_debug_regs(Kf4GsVif1Regs *regs, int set) {
    if (set) {
        memset(&vif, 0, sizeof(vif));
        vif.cl = regs->cl;
        vif.wl = regs->wl;
        vif.mode = regs->mode;
        vif.mask = regs->mask;
        memcpy(vif.row, regs->row, sizeof(vif.row));
        memcpy(vif.col, regs->col, sizeof(vif.col));
        vif.base = regs->base;
        vif.ofst = regs->ofst;
        vif.tops = regs->tops;
        vif.itops = regs->itops;
        vif.top = regs->top;
        vif.itop = regs->itop;
        vif.dbf = (int)regs->dbf;
        vif.mskpath3 = (int)regs->mskpath3;
        vif.mark = regs->mark;
        return 1;
    }
    memset(regs, 0, sizeof(*regs));
    regs->cl = vif.cl;
    regs->wl = vif.wl;
    regs->mode = vif.mode;
    regs->mask = vif.mask;
    memcpy(regs->row, vif.row, sizeof(vif.row));
    memcpy(regs->col, vif.col, sizeof(vif.col));
    regs->base = vif.base;
    regs->ofst = vif.ofst;
    regs->tops = vif.tops;
    regs->itops = vif.itops;
    regs->top = vif.top;
    regs->itop = vif.itop;
    regs->dbf = (uint32_t)vif.dbf;
    regs->mskpath3 = (uint32_t)vif.mskpath3;
    regs->mark = vif.mark;
    return !vif.active;
}

/* ---- Save states: the registers, and a command's data read so far ---------------------------- */
void port_vif1_state(PortStateIo *io) {
    PORT_STATE(io, vif);
    PORT_STATE(io, pending);
}
