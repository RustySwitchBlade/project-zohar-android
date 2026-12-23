/* The shapes for the launcher's screens that RCSS has no way to draw (ui_plate.cpp): the RCSS decorators
 * zohar-plate and zohar-plate-rim for the highlighted entry of a list, zohar-edge-above and zohar-edge-below
 * for the faded edges of a list that scrolls, zohar-halo and zohar-inset for the glow and the dark line of
 * the tabs, and zohar-key-{cross,circle,square,triangle} for PlayStation face button prompts. Called after
 * RmlUi starts and before a document uses them. */
#ifndef ZOHAR_APP_UI_PLATE_H
#define ZOHAR_APP_UI_PLATE_H

void ui_plate_register();

#endif
