/* The saves as the launcher lists and moves them (save_files.h), with a small game of the test's own: the
 * list, an import into free and used slots, and an export to both kinds of file and back. */
#include "save_files.h"
#include "ui_strings.h"

#include "zohar/zsv.h"
#include "zohar/zsv_card.h"
#include "ztest.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

std::string folder;   /* of the store that opens next */
size_t icon_size = 0; /* of the icon beside the block, 0 for none */

int block_check(const void *block, size_t size) {
    if (size != 64)
        return Z_ERROR_FORMAT;
    return static_cast<const unsigned char *>(block)[0] == 7 ? Z_OK : Z_ERROR_CORRUPT;
}

ZsvStore *store_open(const char *program) {
    return folder.empty() ? nullptr : zsv_store_open(folder.c_str(), "test", program ? program : "A", 20);
}

int folder_files(const char *main_pack, int, const uint8_t *block, uint32_t size, ZsvCardFile *files, int max,
                 int *count) {
    if (max < 1 || !main_pack[0])
        return Z_ERROR_NOT_FOUND;
    files[0].data = const_cast<uint8_t *>(block);
    files[0].size = size;
    *count = 1;
    if (icon_size) {
        static std::vector<uint8_t> icon;
        icon.assign(icon_size, 1);
        if (max < 2)
            return Z_ERROR_RANGE;
        std::snprintf(files[1].name, sizeof(files[1].name), "icon.ico");
        files[1].data = icon.data();
        files[1].size = static_cast<uint32_t>(icon.size());
        *count = 2;
    }
    return Z_OK;
}

const ZsvTransfer kGame = {"TEST-00000Game", 1, 12, block_check, store_open, folder_files};

void write_slot(int slot, unsigned char first) {
    unsigned char block[64] = {first, static_cast<unsigned char>(slot)};
    ZsvStore *store = store_open(nullptr);
    ZTEST_CHECK(store && zsv_slot_write(store, slot, block, sizeof(block)) == Z_OK);
    zsv_store_close(store);
}

} // namespace

int main(int argc, char **argv) {
    const std::string root = std::string(argc > 1 ? argv[1] : ".") + "/test_save_files_root/";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root, ec);
    ui_strings_register();
    std::vector<SaveFilesSlot> slots;

    /* Without a folder the list says so and nothing is moved. */
    ZTEST_CHECK(!save_files_list(&kGame, "", &slots));
    ZTEST_CHECK(!save_files_import(&kGame, "", root + "card.mcd", false).good);

    /* The list: the automatic save first and not for export, then the slots by the game's own numbers. */
    folder = root + "from";
    ZTEST_CHECK(save_files_list(&kGame, "", &slots) && slots.empty());
    write_slot(4, 7);
    write_slot(1, 7);
    write_slot(ZSV_SLOT_AUTOSAVE, 7);
    ZTEST_CHECK(save_files_list(&kGame, "", &slots));
    ZTEST_CHECK_EQ(slots.size(), 3);
    ZTEST_CHECK(slots[0].slot == ZSV_SLOT_AUTOSAVE && !slots[0].can_export);
    ZTEST_CHECK_STR(slots[1].name.c_str(), "Slot 1");
    ZTEST_CHECK_STR(slots[2].name.c_str(), "Slot 4");
    ZTEST_CHECK(slots[1].can_export && slots[2].slot == 4);
    ZTEST_CHECK_EQ(slots[1].state.size(), std::strlen("2026-01-31 12:00"));

    /* A date that the system's calendar does not have: the save's time is not part of what is checked. */
    write_slot(5, 7);
    {
        std::fstream file(folder + "/slot005.zsav", std::ios::binary | std::ios::in | std::ios::out);
        file.seekp(32);
        file.write("ÿÿÿÿÿÿÿ", 8);
        ZTEST_CHECK(file.good());
    }
    ZTEST_CHECK(save_files_list(&kGame, "", &slots) && slots.size() == 4);
    ZTEST_CHECK(slots[3].can_export && slots[3].state == "\xE2\x80\x94");
    std::filesystem::remove(folder + "/slot005.zsav", ec);

    /* The kind of file follows its name, then the kind chosen. */
    ZTEST_CHECK(save_files_export(&kGame, "", 1, root + "one", false, "pack").good);
    ZTEST_CHECK(std::filesystem::exists(root + "one.psu"));
    const auto written = std::filesystem::last_write_time(root + "one.psu", ec);
    ZTEST_CHECK(save_files_export(&kGame, "", 4, root + "one", false, "pack").good);
    ZTEST_CHECK(std::filesystem::exists(root + "one (2).psu"));
    ZTEST_CHECK(std::filesystem::last_write_time(root + "one.psu", ec) == written);
    ZTEST_CHECK(save_files_export(&kGame, "", 1, root + "card.MCD", false, "pack").good);
    ZTEST_CHECK(save_files_export(&kGame, "", 4, root + "card.MCD", false, "pack").good);
    ZTEST_CHECK(std::filesystem::file_size(root + "card.MCD", ec) > 8000000);
    ZTEST_CHECK(save_files_export(&kGame, "", 1, root + "named", true, "pack").good);
    ZTEST_CHECK(std::filesystem::exists(root + "named.ps2"));
    /* A card image that is there is taken by the name it has. */
    std::filesystem::rename(root + "named.ps2", root + "named", ec);
    ZTEST_CHECK(save_files_export(&kGame, "", 4, root + "named", true, "pack").good);
    ZTEST_CHECK(!std::filesystem::exists(root + "named.ps2"));
    /* A card named .ps2 is a card image, and takes every save exported to it. */
    ZTEST_CHECK(save_files_export(&kGame, "", 1, root + "phone.ps2", false, "pack").good);
    ZTEST_CHECK(save_files_export(&kGame, "", 4, root + "phone.ps2", false, "pack").good);
    ZTEST_CHECK(!std::filesystem::exists(root + "phone.ps2.psu"));
    ZsvCardCheckReport card = {};
    ZTEST_CHECK_EQ(zsv_card_check_image((root + "phone.ps2").c_str(), &card), Z_OK);
    ZTEST_CHECK_EQ(card.folders, 2);
    /* The card image chosen in the dialog while the name still has the other kind's extension. */
    ZTEST_CHECK(save_files_export(&kGame, "", 1, root + "kept.psu", true, "pack").good);
    ZTEST_CHECK(!std::filesystem::exists(root + "kept.psu"));
    ZTEST_CHECK_EQ(zsv_card_check_image((root + "kept.ps2").c_str(), &card), Z_OK);
    ZTEST_CHECK(save_files_export(&kGame, "", 4, root + "kept.psu", true, "pack").good);
    ZTEST_CHECK(std::filesystem::exists(root + "kept (2).ps2"));
    ZTEST_CHECK(zsv_card_check_image((root + "kept.ps2").c_str(), &card) == Z_OK && card.folders == 1);
    const SaveFilesResult none = save_files_export(&kGame, "", 1, root + "none.psu", false, "");
    ZTEST_CHECK(!none.good && !none.message.empty() && !std::filesystem::exists(root + "none.psu"));

    /* Every used slot in one card, without the automatic save. */
    SaveFilesResult all = save_files_export_all(&kGame, "", root + "all", "pack");
    ZTEST_CHECK(all.good);
    ZTEST_CHECK_STR(all.message.c_str(), ("Exported 2 of 2 saves to " + root + "all.ps2.").c_str());
    ZTEST_CHECK(zsv_card_check_image((root + "all.ps2").c_str(), &card) == Z_OK && card.folders == 2);
    /* Again into the same card: the saves there are replaced. */
    ZTEST_CHECK(save_files_export_all(&kGame, "", root + "all.ps2", "pack").good);
    ZTEST_CHECK(zsv_card_check_image((root + "all.ps2").c_str(), &card) == Z_OK && card.folders == 2);
    /* A damaged save is told and does not keep the others back. */
    write_slot(6, 9);
    all = save_files_export_all(&kGame, "", root + "some.ps2", "pack");
    ZTEST_CHECK(!all.good && all.message.find("Exported 2 of 3 saves") == 0);
    /* More saves than the card has room for: as many as fit, and the card stays whole. */
    folder = root + "many";
    for (int slot = 1; slot <= 12; slot++)
        write_slot(slot, 7);
    icon_size = 1000000;
    all = save_files_export_all(&kGame, "", root + "full.ps2", "pack");
    icon_size = 0;
    ZTEST_CHECK(!all.good && all.message.find("Exported 8 of 12 saves") == 0);
    ZTEST_CHECK(all.message.find("no room for the others") != std::string::npos);
    ZTEST_CHECK(zsv_card_check_image((root + "full.ps2").c_str(), &card) == Z_OK && card.folders == 8);
    /* Nothing to export writes no file. */
    folder = root + "nothing";
    ZTEST_CHECK(!save_files_export_all(&kGame, "", root + "nothing.ps2", "pack").good);
    ZTEST_CHECK(!std::filesystem::exists(root + "nothing.ps2"));

    /* A used slot is kept until the player says otherwise; the others are in all the same. */
    folder = root + "to";
    ZTEST_CHECK(save_files_import(&kGame, "", root + "one.psu", false).good);
    SaveFilesResult r = save_files_import(&kGame, "", root + "card.MCD", false);
    ZTEST_CHECK(!r.good && r.in_use == 1);
    ZTEST_CHECK(save_files_list(&kGame, "", &slots) && slots.size() == 2);
    r = save_files_import(&kGame, "", root + "card.MCD", true);
    ZTEST_CHECK(r.good && r.in_use == 0);
    folder = root + "phone";
    ZTEST_CHECK(save_files_import(&kGame, "", root + "phone.ps2", false).good);
    ZTEST_CHECK(save_files_list(&kGame, "", &slots) && slots.size() == 2);
    ZTEST_CHECK(!save_files_import(&kGame, "", root + "absent.psu", false).good);
    ZTEST_END();
}
