/* The PS Vita's own screen of saved data (the system's save dialog, sceSaveDataDialog) in place of the game's three
   saves: docs/port/VITA.md, "Saves". Its list shows each save the system keeps (its slot's title, place, detail and
   date, vita_savedata.c), the newest first, and for a save a "New Saved Data" of the first slot that is free, up to
   PORT_SAVE_SLOTS. Then the system's own questions and messages: overwrite?, saving or loading, done, or the data
   that could not be read.

   Runs on the game's thread, which waits in sceGsSyncV a vblank at a time while the dialog is up; the renderer draws
   the dialog over the game's last picture (vita_gs_dialog). The SDK has no header for the dialog: its types are
   below, as the system takes them (the layouts as the Vita3K emulator has them, port/platform/vita_save_dialog.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/apputil.h>
#include <psp2/common_dialog.h>
#include <psp2/message_dialog.h>
#include <psp2/rtc.h>

#include "port/save_files.h"
#include "../gs/vita/vita_gs.h"

void sceGsSyncV(int mode);
void port_pad_vita_sticks(void); /* port/sdk/libpad.c */

/* ---- The dialog's types (no SDK header) ----------------------------------------------------------------- */
enum {
    MODE_FIXED = 1,
    MODE_LIST = 2,
    MODE_USER_MSG = 3,
    MODE_SYSTEM_MSG = 4,
    MODE_ERROR_CODE = 5,
};
enum { TYPE_SAVE = 1, TYPE_LOAD = 2 };
enum { FOCUS_LISTHEAD = 0, FOCUS_EMPTYHEAD = 2, FOCUS_DATALATEST = 6 };
enum { STYLE_TITLE_SUBTITLE_DATE = 1 };
enum {
    SYSMSG_NODATA = 1,
    SYSMSG_OVERWRITE = 3,
    SYSMSG_NOSPACE = 4,
    SYSMSG_PROGRESS = 5,
    SYSMSG_FINISHED = 6,
    SYSMSG_FILE_CORRUPTED = 8,
};
enum { BUTTON_TYPE_OK = 0 };
enum { BUTTON_ID_YES = 1, BUTTON_ID_NO = 2 };

typedef struct {
    const SceAppUtilSaveDataSlot *slotList;
    SceUInt slotListSize;
    int focusPos;
    SceAppUtilSaveDataSlotId focusId;
    const SceChar8 *listTitle;
    int itemStyle;
    SceChar8 reserved[28];
} ListParam;

typedef struct {
    int buttonType;
    const SceChar8 *msg;
    SceAppUtilSaveDataSlot targetSlot;
    SceChar8 reserved[32];
} UserMessageParam;

typedef struct {
    int sysMsgType;
    SceInt32 value;
    SceAppUtilSaveDataSlot targetSlot;
    SceChar8 reserved[32];
} SystemMessageParam;

typedef struct {
    int flag;
    SceChar8 reserved[36];
} FinishParam;

typedef struct {
    SceUInt32 sdkVersion;
    SceCommonDialogParam commonParam;
    int mode;
    int dispType;
    void *fixedParam;
    ListParam *listParam;
    UserMessageParam *userMsgParam;
    SystemMessageParam *sysMsgParam;
    void *errorCodeParam;
    void *progressBarParam;
    void *slotConfParam;
    int flag;
    void *userdata;
    SceChar8 reserved[32];
} DialogParam;

typedef struct {
    SceInt32 mode;
    SceInt32 result;
    SceInt32 buttonId;
    SceInt32 slotId;
    void *slotInfo;
    void *userdata;
    SceChar8 reserved[32];
} DialogResult;

_Static_assert(sizeof(SceAppUtilSaveDataSlot) == 0x10, "a slot");
_Static_assert(sizeof(ListParam) == 0x34, "the list's parameters");
_Static_assert(sizeof(DialogResult) == 0x38, "the result");

int sceSaveDataDialogInit(const DialogParam *param);
int sceSaveDataDialogContinue(const DialogParam *param);
SceCommonDialogStatus sceSaveDataDialogGetStatus(void);
SceCommonDialogStatus sceSaveDataDialogGetSubStatus(void);
int sceSaveDataDialogGetResult(DialogResult *result);
int sceSaveDataDialogFinish(const FinishParam *param);
int sceSaveDataDialogTerm(void);
int sceSaveDataDialogSubClose(void);

/* ---- The pages --------------------------------------------------------------------------------------------- */
enum { PAGE_LIST, PAGE_OVERWRITE, PAGE_WORKING, PAGE_WORKED, PAGE_DONE, PAGE_CLOSING };

static struct {
    DialogParam param; /* (static: its common part's check is made from its address) */
    ListParam list;
    SystemMessageParam message;
    UserMessageParam user;
    SceAppUtilSaveDataSlot slots[PORT_SAVE_SLOTS + 1];
    SceAppUtilSaveDataSlotEmptyParam empty;
    int load;
} d;

static void begin_param(int mode) {
    memset(&d.param, 0, sizeof(d.param));
    _sceCommonDialogSetMagicNumber(&d.param.commonParam);
    d.param.sdkVersion = PSP2_SDK_VERSION;
    d.param.mode = mode;
    d.param.dispType = d.load ? TYPE_LOAD : TYPE_SAVE;
}

/* The list: the saves the system keeps, the newest first, and for a save the first slot that is free */
static int fill_list(void) {
    static SceAppUtilSaveDataSlotParam param;
    static SceDateTime when[PORT_SAVE_SLOTS];
    static int used[PORT_SAVE_SLOTS];
    int count = 0, free_slot = -1;

    for (int i = 0; i < PORT_SAVE_SLOTS; i++) {
        const int has_slot = sceAppUtilSaveDataSlotGetParam((unsigned)i, &param, NULL) >= 0;
        if (has_slot && port_save_record(i, NULL) != PORT_SAVE_EMPTY) {
            used[count] = i;
            when[count] = param.modifiedTime;
            count++;
        } else if (!has_slot && free_slot < 0) { /* (a slot with no save in it, left by a test, is neither) */
            free_slot = i;
        }
    }
    for (int i = 1; i < count; i++) { /* (the newest first) */
        for (int j = i; j > 0; j--) {
            SceUInt64 a, b;
            sceRtcGetTick(&when[j - 1], (SceRtcTick *)&a);
            sceRtcGetTick(&when[j], (SceRtcTick *)&b);
            if (b <= a) {
                break;
            }
            const int u = used[j]; used[j] = used[j - 1]; used[j - 1] = u;
            const SceDateTime t = when[j]; when[j] = when[j - 1]; when[j - 1] = t;
        }
    }
    memset(d.slots, 0, sizeof(d.slots));
    memset(&d.empty, 0, sizeof(d.empty));
    int n = 0;
    if (!d.load && free_slot >= 0) {
        d.slots[n].id = (SceAppUtilSaveDataSlotId)free_slot;
        d.slots[n].emptyParam = &d.empty; /* ("New Saved Data", the system's words) */
        n++;
    }
    for (int i = 0; i < count; i++) {
        d.slots[n++].id = (SceAppUtilSaveDataSlotId)used[i];
    }
    return n;
}

static void show_list(int count, int first) {
    begin_param(MODE_LIST);
    memset(&d.list, 0, sizeof(d.list));
    d.list.slotList = d.slots;
    d.list.slotListSize = (SceUInt)count;
    d.list.focusPos = FOCUS_LISTHEAD;
    d.list.itemStyle = STYLE_TITLE_SUBTITLE_DATE;
    d.param.listParam = &d.list;
    const int err = first ? sceSaveDataDialogInit(&d.param) : sceSaveDataDialogContinue(&d.param);
    if (err < 0) {
        fprintf(stderr, "[saves] the system's list of saved data: 0x%08x\n", (unsigned)err);
    }
}

static int show_message(int type, int slot) {
    begin_param(MODE_SYSTEM_MSG);
    memset(&d.message, 0, sizeof(d.message));
    d.message.sysMsgType = type;
    d.message.targetSlot.id = slot >= 0 ? (SceAppUtilSaveDataSlotId)slot : 0;
    d.message.targetSlot.emptyParam = &d.empty;
    d.param.sysMsgParam = &d.message;
    const int err = sceSaveDataDialogContinue(&d.param);
    if (err < 0) {
        fprintf(stderr, "[saves] the system's message %d: 0x%08x\n", type, (unsigned)err);
    }
    return err;
}

static void show_text(const char *text, int slot) {
    begin_param(MODE_USER_MSG);
    memset(&d.user, 0, sizeof(d.user));
    d.user.buttonType = BUTTON_TYPE_OK;
    d.user.msg = (const SceChar8 *)text;
    d.user.targetSlot.id = slot >= 0 ? (SceAppUtilSaveDataSlotId)slot : 0;
    d.user.targetSlot.emptyParam = &d.empty;
    d.param.userMsgParam = &d.user;
    sceSaveDataDialogContinue(&d.param);
}

static void finish(void) {
    FinishParam f;
    memset(&f, 0, sizeof(f));
    const int err = sceSaveDataDialogFinish(&f);
    if (err < 0) {
        fprintf(stderr, "[saves] the system's screen not closed: 0x%08x\n", (unsigned)err);
    }
}

int port_saves_system_screen(int load, int (*act)(int slot)) {
    if (!port_saves_available() || strcmp(port_saves_folder(), "savedata0:") != 0) {
        return -1; /* (the game's own screens: --saves DIR, or none) */
    }
    memset(&d, 0, sizeof(d));
    d.load = load;
    const int count = fill_list();
    int page = PAGE_LIST, slot = -1, waited = 0, done = 0;

    const char *test = getenv("KF4_VITA_DIALOG_SLOT"); /* (a test: as if that slot were chosen in the list) */
    if (test != NULL) {
        slot = atoi(test);
        begin_param(MODE_SYSTEM_MSG);
        d.message.sysMsgType = SYSMSG_PROGRESS;
        d.message.targetSlot.id = (SceAppUtilSaveDataSlotId)slot;
        d.message.targetSlot.emptyParam = &d.empty;
        d.param.sysMsgParam = &d.message;
        page = PAGE_WORKING;
        if (sceSaveDataDialogInit(&d.param) < 0) {
            return -1;
        }
    } else if (count == 0) { /* (nothing to load) */
        begin_param(MODE_SYSTEM_MSG);
        d.message.sysMsgType = SYSMSG_NODATA;
        d.message.targetSlot.emptyParam = &d.empty;
        d.param.sysMsgParam = &d.message;
        page = PAGE_DONE;
        if (sceSaveDataDialogInit(&d.param) < 0) {
            return -1;
        }
    } else {
        show_list(count, 1);
        if (sceSaveDataDialogGetStatus() != SCE_COMMON_DIALOG_STATUS_RUNNING) {
            return -1;
        }
    }
    vita_gs_dialog(1);
    for (;;) {
        sceGsSyncV(0);
        if (sceSaveDataDialogGetStatus() != SCE_COMMON_DIALOG_STATUS_RUNNING) {
            break; /* (closed: the last page's Finish, or the system's own) */
        }
        if (page == PAGE_WORKING) {
            /* the message on the screen a moment, then the save written or read (the dialog stands still meanwhile) */
            if (++waited < 20) {
                continue;
            }
            done = act(slot);
            fprintf(stderr, "[saves] %s slot %d: %s\n", load ? "load from" : "save in", slot, done ? "done" : "failed");
            /* (the spinning message is closed before another page can take its place) */
            const int err = sceSaveDataDialogSubClose();
            if (err < 0) {
                fprintf(stderr, "[saves] the system's message not closed: 0x%08x\n", (unsigned)err);
            }
            page = PAGE_WORKED;
            continue;
        }
        if (sceSaveDataDialogGetSubStatus() != SCE_COMMON_DIALOG_STATUS_FINISHED || page == PAGE_CLOSING) {
            continue;
        }
        DialogResult r;
        memset(&r, 0, sizeof(r));
        sceSaveDataDialogGetResult(&r);
        switch (page) {
        case PAGE_WORKED: /* (the spinning message closed) */
            if (done && load && getenv("KF4_VITA_DIALOG_FINISHED") == NULL) { /* (a test: the save's "complete" after) */
                finish();
                page = PAGE_CLOSING;
            } else if (done) {
                show_message(SYSMSG_FINISHED, slot);
                page = PAGE_DONE;
            } else {
                if (load) {
                    show_message(SYSMSG_FILE_CORRUPTED, slot);
                } else {
                    show_text("The save could not be written.", slot);
                }
                page = PAGE_DONE;
            }
            break;
        case PAGE_LIST:
            if (r.result != SCE_COMMON_DIALOG_RESULT_OK) {
                finish();
                page = PAGE_CLOSING;
                break;
            }
            slot = r.slotId;
            if (!load && sceAppUtilSaveDataSlotGetParam((unsigned)slot, &(SceAppUtilSaveDataSlotParam){0}, NULL) >= 0) {
                show_message(SYSMSG_OVERWRITE, slot);
                page = PAGE_OVERWRITE;
            } else {
                show_message(SYSMSG_PROGRESS, slot);
                page = PAGE_WORKING;
                waited = 0;
            }
            break;
        case PAGE_OVERWRITE:
            if (r.result == SCE_COMMON_DIALOG_RESULT_OK && r.buttonId == BUTTON_ID_YES) {
                show_message(SYSMSG_PROGRESS, slot);
                page = PAGE_WORKING;
                waited = 0;
            } else {
                show_list(fill_list(), 0);
                page = PAGE_LIST;
            }
            break;
        default: /* (a message read) */
            finish();
            page = PAGE_CLOSING;
            break;
        }
    }
    sceSaveDataDialogTerm();
    port_pad_vita_sticks(); /* (the dialog left the controller read without its sticks) */
    vita_gs_dialog(0);
    sceGsSyncV(0); /* (the game's own picture back) */
    return done;
}

/* ---- The system's boxes round a piece of work (the import of a PS2's saves: port/platform/import_saves.c) ---- */
static int box_up(const SceMsgDialogParam *param) {
    const int err = sceMsgDialogInit(param);

    if (err < 0) {
        fprintf(stderr, "[vita] sceMsgDialogInit: 0x%08x\n", (unsigned)err);
    }
    return err >= 0;
}

static void box_down(void) {
    while (sceMsgDialogGetStatus() == SCE_COMMON_DIALOG_STATUS_RUNNING) {
        sceGsSyncV(0);
    }
    sceMsgDialogTerm();
}

/* "Please wait" while `work` runs, which stands still meanwhile, then what it says, with OK. KF4_VITA_BOX_CLOSE=N, a test:
   the box closed after N vblanks with no button. */
void port_vita_box_screen(int (*work)(char *message, size_t room)) {
    static char message[1024];
    const char *test = getenv("KF4_VITA_BOX_CLOSE");
    int left = test != NULL ? atoi(test) : -1;
    SceMsgDialogParam param;
    SceMsgDialogSystemMessageParam wait;
    SceMsgDialogUserMessageParam said;
    int i;

    sceMsgDialogParamInit(&param);
    memset(&wait, 0, sizeof(wait));
    wait.sysMsgType = SCE_MSG_DIALOG_SYSMSG_TYPE_WAIT;
    param.mode = SCE_MSG_DIALOG_MODE_SYSTEM_MSG;
    param.sysMsgParam = &wait;
    vita_gs_dialog(1);
    const int waiting = box_up(&param);
    for (i = 0; waiting && i < 40; i++) {
        sceGsSyncV(0);
    }
    work(message, sizeof(message));
    if (waiting) {
        sceMsgDialogClose();
        box_down();
    }
    sceMsgDialogParamInit(&param);
    memset(&said, 0, sizeof(said));
    said.buttonType = SCE_MSG_DIALOG_BUTTON_TYPE_OK;
    said.msg = (const SceChar8 *)message;
    param.mode = SCE_MSG_DIALOG_MODE_USER_MSG;
    param.userMsgParam = &said;
    if (box_up(&param)) {
        while (left > 0 && sceMsgDialogGetStatus() == SCE_COMMON_DIALOG_STATUS_RUNNING) {
            sceGsSyncV(0);
            if (--left == 0) {
                sceMsgDialogClose();
            }
        }
        box_down();
    }
    port_pad_vita_sticks(); /* (the dialog left the controller read without its sticks) */
    vita_gs_dialog(0);
    sceGsSyncV(0);
}
