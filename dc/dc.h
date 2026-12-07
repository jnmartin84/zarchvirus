/*
 * dc.h - what the Dreamcast files share.
 */
#ifndef DC_H
#define DC_H

/* The PowerVR display of the hw backend's pages (render_pvr.c). */
int  pvr_display_init(void);
void pvr_present(void);

#endif
