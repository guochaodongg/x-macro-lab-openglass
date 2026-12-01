#ifndef CLOCK_UI_H
#define CLOCK_UI_H

#ifdef __cplusplus
extern "C" {
#endif

/* Renders the clock screen once and then keeps it refreshed in a task. */
void clock_ui_start(void);

/* Draws the screen once (LCD must already be initialised). */
void clock_ui_render(void);

#ifdef __cplusplus
}
#endif

#endif
