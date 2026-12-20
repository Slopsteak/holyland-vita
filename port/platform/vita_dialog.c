/* The PS Vita's start: the Auto-Upload warning (docs/port/VITA.md, "Saves"). With a PSN account on the Vita, PS Plus's
   Auto-Upload may send the game's saved data to PlayStation Network storage; this game is not an official title, so
   the player is told before the title, in the system's own message box, until they choose "Don't Warn Me Again".
   Whether Auto-Upload is on cannot be read (the setting was not found; the registry is closed to the game), so it is
   said as "if".

   The box is the system's (sceMsgDialog), drawn by the system into a picture of ours: it is shown before the game's
   renderer starts, on two black buffers of its own, and the GPU is let go again before the renderer takes it. */
#include "vita_dialog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void port_pad_vita_sticks(void);

#include <psp2/appmgr.h>
#include <psp2/common_dialog.h>
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/message_dialog.h>
#include <psp2/np/mgr.h>
#include <psp2/sysmodule.h>

#include "port/vita.h"

#include "port/settings.h"
#include "vita_savedata.h"

#define W 960
#define H 544
#define STRIDE 960
#define BUFFERS 2

static const char WARNING[] =
    "If PS Plus Auto-Upload is turned on, saves may be sent to PlayStation Network storage. This game is not an "
    "official PlayStation Vita title. Uploaded data may be rejected, and could even result in a ban.";
static const char WHERE[] =
    "Auto-Upload is in Settings > PS Plus > Auto-Upload.\n\nSettings will open now. The game stays open: come back to "
    "it from the home screen when you are done.";

typedef struct {
    void *pixels;
} Shown;

static void shown(const void *data) {
    const Shown *s = (const Shown *)data;
    SceDisplayFrameBuf buffer;
    memset(&buffer, 0, sizeof(buffer));
    buffer.size = sizeof(buffer);
    buffer.base = s->pixels;
    buffer.pitch = STRIDE;
    buffer.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    buffer.width = W;
    buffer.height = H;
    sceDisplaySetFrameBuf(&buffer, SCE_DISPLAY_SETBUF_NEXTFRAME);
    port_vita_flips++; /* (the freeze watch's beat) */
    sceDisplayWaitVblankStart();
}

/* GPU memory mapped for the chip: its block, or a negative UID */
static SceUID gpu_alloc(SceKernelMemBlockType type, size_t size, size_t align, void **at) {
    size = (size + align - 1) & ~(align - 1);
    const SceUID block = sceKernelAllocMemBlock("kf4-dialog", type, size, NULL);
    if (block < 0) {
        return block;
    }
    sceKernelGetMemBlockBase(block, at);
    if (sceGxmMapMemory(*at, size, SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE) < 0) {
        sceKernelFreeMemBlock(block);
        return -1;
    }
    return block;
}

static void gpu_free(SceUID block, void *at) {
    if (block >= 0) {
        sceGxmUnmapMemory(at);
        sceKernelFreeMemBlock(block);
    }
}

/* Shows one message box with `type`'s buttons (`buttons` for three) and returns the button chosen (1..3), 0 when
   none (the box failed, or was closed another way). The GPU must be ours: init_gpu. */
static struct {
    SceUID block[BUFFERS], depth_block;
    void *pixels[BUFFERS], *depth;
    SceGxmSyncObject *sync[BUFFERS];
    int up, front;
} gpu;

static int init_gpu(void) {
    SceGxmInitializeParams init;
    memset(&init, 0, sizeof(init));
    init.displayQueueMaxPendingCount = 1;
    init.displayQueueCallback = shown;
    init.displayQueueCallbackDataSize = sizeof(Shown);
    init.parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE;
    int err = sceGxmInitialize(&init);
    if (err < 0) {
        fprintf(stderr, "[vita] the warning's sceGxmInitialize: 0x%08x\n", (unsigned)err);
        return 0;
    }
    gpu.up = 1;
    for (int i = 0; i < BUFFERS; i++) {
        gpu.block[i] = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, STRIDE * H * 4, 256 * 1024, &gpu.pixels[i]);
        if (gpu.block[i] < 0 || sceGxmSyncObjectCreate(&gpu.sync[i]) < 0) {
            return 0;
        }
        memset(gpu.pixels[i], 0, STRIDE * H * 4); // (black, with the box over it)
    }
    const size_t depth_size = ((W + 31) & ~31u) * ((H + 31) & ~31u) * 4;
    gpu.depth_block = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, depth_size, 4 * 1024, &gpu.depth);
    return gpu.depth_block >= 0;
}

static void end_gpu(void) {
    if (!gpu.up) {
        return;
    }
    sceGxmDisplayQueueFinish();
    for (int i = 0; i < BUFFERS; i++) {
        if (gpu.sync[i] != NULL) {
            sceGxmSyncObjectDestroy(gpu.sync[i]);
        }
        gpu_free(gpu.block[i], gpu.pixels[i]);
    }
    gpu_free(gpu.depth_block, gpu.depth);
    sceGxmTerminate();
    memset(&gpu, 0, sizeof(gpu));
}

static int test_frames; /* KF4_VITA_UPLOAD_WARNING=N, a test: the box's picture after N frames to warning.raw, and closed */

static int ask(const char *text, SceMsgDialogButtonType type, SceMsgDialogButtonsParam *buttons) {
    SceMsgDialogUserMessageParam message;
    memset(&message, 0, sizeof(message));
    message.buttonType = type;
    message.msg = (const SceChar8 *)text;
    message.buttonParam = buttons;
    SceMsgDialogParam param;
    sceMsgDialogParamInit(&param);
    param.mode = SCE_MSG_DIALOG_MODE_USER_MSG;
    param.userMsgParam = &message;
    int err = sceMsgDialogInit(&param);
    if (err < 0) {
        fprintf(stderr, "[vita] sceMsgDialogInit: 0x%08x\n", (unsigned)err);
        return 0;
    }
    for (;;) {
        const int back = gpu.front, next = gpu.front ^ 1;
        SceCommonDialogUpdateParam update;
        memset(&update, 0, sizeof(update));
        update.renderTarget.colorFormat = SCE_GXM_COLOR_FORMAT_A8B8G8R8;
        update.renderTarget.surfaceType = SCE_GXM_COLOR_SURFACE_LINEAR;
        update.renderTarget.width = W;
        update.renderTarget.height = H;
        update.renderTarget.strideInPixels = STRIDE;
        update.renderTarget.colorSurfaceData = gpu.pixels[next];
        update.renderTarget.depthSurfaceData = gpu.depth;
        update.displaySyncObject = gpu.sync[next];
        sceGxmDisplayQueueFinish(); // (the chip is done with the buffer, which is not on the screen, before it is cleared)
        memset(gpu.pixels[next], 0, STRIDE * H * 4);
        sceCommonDialogUpdate(&update);
        Shown s = {gpu.pixels[next]};
        sceGxmDisplayQueueAddEntry(gpu.sync[back], gpu.sync[next], &s);
        gpu.front = next;
        if (test_frames > 0 && --test_frames == 0) {
            sceGxmDisplayQueueFinish();
            char path[512];
            snprintf(path, sizeof(path), "%s/warning.raw", port_data_dir());
            FILE *f = fopen(path, "wb");
            if (f != NULL) {
                fwrite(gpu.pixels[next], 4, STRIDE * H, f);
                fclose(f);
            }
            sceMsgDialogClose();
        }
        if (sceMsgDialogGetStatus() == SCE_COMMON_DIALOG_STATUS_FINISHED) {
            break;
        }
    }
    SceMsgDialogResult result;
    memset(&result, 0, sizeof(result));
    sceMsgDialogGetResult(&result);
    sceMsgDialogTerm();
    port_pad_vita_sticks(); /* (port/sdk/libpad.c: the dialog leaves the controller read without its sticks) */
    return result.result == SCE_COMMON_DIALOG_RESULT_OK ? (int)result.buttonId : 0;
}

/* A PSN account set up on the Vita: the PSN library has its ID (offline too; the registry, where VitaShell reads it, is
   closed to an application like this one) */
static int has_account(void) {
    int err = sceSysmoduleLoadModule(SCE_SYSMODULE_NP);
    if (err >= 0) {
        err = sceNpInit(NULL, NULL);
    }
    SceNpId id;
    memset(&id, 0, sizeof(id));
    if (err >= 0) {
        err = sceNpManagerGetNpId(&id);
        sceNpTerm();
    }
    const int has = err >= 0 && id.onlineId.data[0] != 0;
    fprintf(stderr, "[vita] PSN account: %s (0x%08x)\n", has ? "set up" : "none", (unsigned)err);
    return has;
}

void port_vita_upload_warning(void) {
    // (a scripted run reads no settings, and shows it only with KF4_VITA_UPLOAD_WARNING=1, a test)
    const char *forced = getenv("KF4_VITA_UPLOAD_WARNING");
    if (forced == NULL && (!port_settings_active() || port_settings.upload_warning_off)) {
        return;
    }
    if (!has_account() && forced == NULL) {
        return;
    }
    test_frames = forced != NULL ? atoi(forced) : 0;
    if (!port_vita_apputil_init() || !init_gpu()) {
        end_gpu();
        return;
    }
    SceMsgDialogButtonsParam buttons;
    memset(&buttons, 0, sizeof(buttons));
    buttons.msg1 = "Proceed";
    buttons.msg2 = "Turn Off Auto-Upload";
    buttons.msg3 = "Don't Warn Me Again";
    const int chosen = ask(WARNING, SCE_MSG_DIALOG_BUTTON_TYPE_3BUTTONS, &buttons);
    fprintf(stderr, "[vita] the Auto-Upload warning: button %d\n", chosen);
    if (chosen == 3) {
        port_settings.upload_warning_off = 1;
        port_settings_save();
    }
    if (chosen == 2 && ask(WHERE, SCE_MSG_DIALOG_BUTTON_TYPE_OK, NULL) == 1 && forced == NULL) {
        const int err = sceAppMgrLaunchAppByUri(0x20000, "settings_dlg:");
        fprintf(stderr, "[vita] Settings opened: 0x%08x\n", (unsigned)err);
    }
    end_gpu();
}
