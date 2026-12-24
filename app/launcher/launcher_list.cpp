#include "launcher_list.h"

#include "zohar/zp.h"

#include <RmlUi/Core.h>

#include <algorithm>
#include <cmath>
#include <cstring>

/* The room kept between the focused row and the list's edges, for the fades, in rem. */
static const float kScrollRoom = 3.5f;

void launcher_list_reveal(LauncherList &list, Rml::Element *row) {
    list.document->UpdateDocument();
    const float room = kScrollRoom * launcher_rem(list.document), now = list.rows->GetScrollTop(),
                height = list.rows->GetClientHeight();
    const float top = row->GetAbsoluteOffset(Rml::BoxArea::Border).y -
                      list.rows->GetAbsoluteOffset(Rml::BoxArea::Padding).y + now;
    const float bottom = top + row->GetOffsetHeight();
    if (top - room < now)
        list.rows->SetScrollTop(std::max(0.0f, top - room));
    else if (bottom + room > now + height)
        list.rows->SetScrollTop(std::min(bottom + room - height, list.rows->GetScrollHeight() - height));
}

void launcher_list_mark_edges(LauncherList &list) {
    list.scroll = list.rows->GetScrollTop();
    list.box->SetClass("more-above", list.scroll > 2.0f);
    list.box->SetClass("more-below",
                       list.scroll + list.rows->GetClientHeight() < list.rows->GetScrollHeight() - 2.0f);
}

bool launcher_list_scrolled(const LauncherList &list) {
    return std::fabs(list.scroll - list.rows->GetScrollTop()) > 0.01f;
}

float launcher_rem(Rml::ElementDocument *document) {
    return document->GetComputedValues().font_size();
}

std::string launcher_encode(const std::string &text) {
    return Rml::StringUtilities::EncodeRml(text);
}

std::string launcher_accents_up(std::string text) {
    for (size_t i = 1; i < text.size(); i++) {
        const unsigned char lead = static_cast<unsigned char>(text[i - 1]), c = static_cast<unsigned char>(text[i]);
        if (lead == 0xC3 && c >= 0xA0 && c <= 0xBE && c != 0xB7) /* U+00E0 to U+00FE without the division sign */
            text[i] = static_cast<char>(c - 0x20);
    }
    return text;
}

std::string launcher_fitted(Rml::Element *element, std::string text, float width) {
    const auto fits = [&](const std::string &t) {
        return static_cast<float>(Rml::ElementUtilities::GetStringWidth(element, t)) <= width;
    };
    if (fits(text))
        return text;
    while (!text.empty()) {
        while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80)
            text.pop_back(); /* the later bytes of a letter */
        if (!text.empty())
            text.pop_back();
        while (!text.empty() && (text.back() == ' ' || text.back() == ','))
            text.pop_back();
        if (fits(text + "\xE2\x80\xA6"))
            break;
    }
    return text + "\xE2\x80\xA6";
}

Rml::Element *launcher_with_class(Rml::Element *element, const char *name) {
    while (element && !element->IsClassSet(name))
        element = element->GetParentNode();
    return element;
}

void launcher_add_tab(Rml::ElementDocument *document, Rml::Element *tabs) {
    Rml::ElementPtr tab = document->CreateElement("div");
    tab->SetClass("category", true);
    tab->SetInnerRML("<div class=\"hit\"/><div class=\"halo\"/><div class=\"fill\"/><span/>");
    tabs->AppendChild(std::move(tab));
}

bool launcher_touch(Rml::ElementDocument *document) {
    return document->GetElementById("body")->IsClassSet("touch");
}

bool launcher_touch_pad(int device) {
#if defined(__ANDROID__)
    char name[64];
    return zp_gamepad_name(device, name, sizeof(name)) == Z_OK && !std::strcmp(name, "Zohar Touch Controls");
#else
    (void)device;
    return false;
#endif
}

void launcher_mark_arrows(Rml::Element *value, bool left, bool right) {
    value->GetFirstChild()->SetClass("at-end", !left);
    value->GetLastChild()->SetClass("at-end", !right);
}
