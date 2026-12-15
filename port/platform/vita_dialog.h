/* The PS Vita's start: the Auto-Upload warning (port/platform/vita_dialog.c) */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* At start, before the renderer: the warning, when a PSN account is set up and the player has not turned it off */
void port_vita_upload_warning(void);

#ifdef __cplusplus
}
#endif
