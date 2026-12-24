/* What the launcher's Settings and Mods screens share: a list of rows that scrolls, with edges that fade
 * where there is more behind them, and the writing of texts into the document. */
#ifndef ZOHAR_APP_LAUNCHER_LIST_H
#define ZOHAR_APP_LAUNCHER_LIST_H

#include <cstdint>
#include <string>

namespace Rml {
class Element;
class ElementDocument;
}

/* A chosen row dips for a moment (.is-pressed). */
const uint64_t kRowPressNs = 120000000ull;

/* The parts of a row that has the violet plate, up to its name. */
#define LAUNCHER_ROW_START "<div class=\"rim\"/><div class=\"plate\"/><span class=\"row-name\"/>"
/* And a value between its two arrows. */
#define LAUNCHER_ROW_VALUE                                                                                             \
    "<div class=\"value\"><span class=\"arrow arrow-left\">\xE2\x97\x80</span><span class=\"value-text\"/>"            \
    "<span class=\"arrow arrow-right\">\xE2\x96\xB6</span></div>"

/* Dims the arrows of a value (the element of LAUNCHER_ROW_VALUE) that has nothing further in their direction. */
void launcher_mark_arrows(Rml::Element *value, bool left, bool right);

struct LauncherList {
    Rml::ElementDocument *document = nullptr;
    Rml::Element *box = nullptr, *rows = nullptr;
    float scroll = 0.0f; /* when the edges were last looked at */
};

/* Scrolls a row into sight, clear of the faded edges. */
void launcher_list_reveal(LauncherList &list, Rml::Element *row);
/* The edge with more behind it fades out. */
void launcher_list_mark_edges(LauncherList &list);
/* Whether the list has scrolled since. */
bool launcher_list_scrolled(const LauncherList &list);

/* 1rem in pixels. */
float launcher_rem(Rml::ElementDocument *document);
/* A text for SetInnerRML. */
std::string launcher_encode(const std::string &text);
/* The text cut to a width in pixels, with three dots when something is left out. */
std::string launcher_fitted(Rml::Element *element, std::string text, float width);
/* The accented letters of a heading as capitals: the style sheet's uppercase changes a to z alone. */
std::string launcher_accents_up(std::string text);
/* The ancestor of an element, or itself, that has the class. */
Rml::Element *launcher_with_class(Rml::Element *element, const char *name);
/* Whether the document shows buttons to tap instead of the names of keys (HOME_FAMILY_TOUCH). */
bool launcher_touch(Rml::ElementDocument *document);
/* Whether a gamepad is the one drawn on the phone's screen (android/, ZoharPadBridge.java). */
bool launcher_touch_pad(int device);
/* Adds a tab to a row of tabs; its text is its last child. */
void launcher_add_tab(Rml::ElementDocument *document, Rml::Element *tabs);

#endif
