/* The probes and the battle tools of Episode III: the arguments battle=, effect= and the battle keys, the report's
 * battle section, the switches and the key of the pick tool. The game's code is linked in as it is in the program, but
 * no game data is read and no battle runs: the tests run on the arguments' parsers and on the report's writer. */
#include "x3_battle_pilot.h"
#include "x3_battle_report.h"
#include "x3_battle_tools.h"
#include "x3_effect_probe.h"
#include "x3_files.h"
#include "x3_pick.h"
#include "x3_release.h"
#include "x3_sound_probe.h"
#include "main/srs.h"
#include "main/xc_decode.h"
#include "main/xglCdReadQueue.h"
#include "main/xgl_cd.h"
#include "zohar/zfs.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef printf

static int failures;

static void check(int condition, const char *what) {
    if (!condition) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

/* The battle section as text. */
static void section_text(char *text, size_t size) {
    FILE *file = tmpfile();
    ZreportWriter *writer;
    size_t length;

    if (!file) {
        text[0] = 0;
        return;
    }
    writer = zreport_writer_create(file);
    x3_battle_report_write(writer);
    zreport_writer_finish(writer);
    rewind(file);
    length = fread(text, 1, size - 1, file);
    text[length] = 0;
    fclose(file);
}

static void test_report(void) {
    static char text[65536];

    x3_battle_report_reset();
    section_text(text, sizeof(text));
    check(strstr(text, "\"battle\": null") != 0, "no battle: the section is null");

    x3_battle_report_begin(12, 14, 2, 0);
    check(x3_battle_report_active(), "a battle is active after its begin");
    x3_battle_report_unit(1, 1, 0, 900, 12);
    x3_battle_report_unit(40, 40, 1, 300, 1);
    x3_battle_report_turn(1, 0, 1);
    x3_battle_report_command(1, 1, 0);
    x3_battle_report_hit_begin(1, 40, 1, 150);
    check(x3_battle_report_attacker() == 1, "the attacker of a hit is known while it is paid");
    x3_battle_report_hp(40, -150, 300, 150);
    x3_battle_report_hit_end();
    check(x3_battle_report_attacker() == -1, "no attacker outside a hit");
    x3_battle_report_turn(40, 1, 1);
    x3_battle_report_command(40, 2, 7);
    x3_battle_report_hit_begin(40, 1, 1, 70);
    x3_battle_report_hp(1, -70, 900, 830);
    x3_battle_report_hit_end();
    x3_battle_report_hp(1, 40, 830, 870);
    x3_battle_report_effect(0x1003200A);
    x3_battle_report_effect(0x1003200A);
    x3_battle_report_pilot(1, X3_BATTLE_PILOT_ATTACK, 0);
    x3_battle_report_tool(40, X3_BATTLE_TOOL_WIN, 0);
    x3_battle_report_end(X3_BATTLE_END_WON, 2);
    check(!x3_battle_report_active(), "the battle is over after its end");
    x3_battle_report_result(520, 10, 300, 1);
    x3_battle_report_level(1, 12, 13);
    check(x3_battle_report_turns() == 2, "two turns are counted");

    section_text(text, sizeof(text));
    check(strstr(text, "\"formation_asked\": 12") && strstr(text, "\"formation\": 14"), "the identity of the battle");
    check(strstr(text, "\"outcome\": \"won\"") != 0, "the outcome is won");
    check(strstr(text, "\"rounds\": 2") != 0, "the rounds of the advance block");
    check(strstr(text, "\"party\": 1") && strstr(text, "\"enemies\": 1"), "a turn for each side");
    check(strstr(text, "\"attack\": 1") && strstr(text, "\"arts\": 1"), "the commands are counted by kind");
    check(strstr(text, "\"damage_dealt\": 150") && strstr(text, "\"damage_taken\": 150"),
          "the damage of the enemy unit");
    check(strstr(text, "\"damage_dealt\": 70") != 0, "the damage of the party unit");
    check(strstr(text, "\"healed\": 40") != 0, "the healing is counted apart");
    check(strstr(text, "\"effects_started\": 2") != 0, "the effects are counted");
    check(strstr(text, "\"exp\": 520") && strstr(text, "\"levels_gained\": 1"), "the result is in the section");
    check(strstr(text, "\"turn\"") && strstr(text, "\"hit\"") && strstr(text, "\"hp\"") && strstr(text, "\"pilot\"") &&
              strstr(text, "\"tool\""),
          "the log has the kinds of line");
    check(strcmp(x3_battle_report_end_name(99), "other") == 0, "an end that is not known");

    /* A battle that the run left while it was on. */
    x3_battle_report_begin(0, 1, 0, 0);
    section_text(text, sizeof(text));
    check(strstr(text, "\"outcome\": \"running\"") != 0, "a battle that has not ended is running");
    x3_battle_report_reset();
}

static void test_tools(void) {
    check(x3_battle_tools_read_argument("invincible=both") == 1 && x3_battle_tools_invincible() == X3_INVINCIBLE_BOTH,
          "invincible=both");
    check(x3_battle_tools_read_argument("invincible=sideways") == 1 &&
              x3_battle_tools_invincible() == X3_INVINCIBLE_BOTH,
          "a bad value is logged and the setting stays");
    check(x3_battle_tools_read_argument("invincible=off") == 1 && x3_battle_tools_invincible() == X3_INVINCIBLE_NONE,
          "invincible=off");
    check(x3_battle_tools_read_argument("ichigeki=1") == 1 && x3_battle_tools_ichigeki() == 1, "ichigeki=1");
    check(x3_battle_tools_read_argument("defeat=1") == 1 && x3_battle_tools_defeat() == 1, "defeat=1");
    check(x3_battle_tools_read_argument("defeat=2") == 1 && x3_battle_tools_defeat() == 1, "defeat=2 is refused");
    check(x3_battle_tools_read_argument("stock=1") == 1 && x3_battle_tools_stock() == 1, "stock=1");
    check(x3_battle_tools_read_argument("stock=0") == 1 && x3_battle_tools_stock() == 0, "stock=0");
    check(x3_battle_tools_read_argument("pilot=1") == 1 && x3_battle_pilot_enabled() == 1, "pilot=1");
    check(x3_battle_tools_read_argument("pilot=0") == 1 && x3_battle_pilot_enabled() == 0, "pilot=0");
    check(x3_battle_tools_read_argument("pilot=2") == 1 && x3_battle_pilot_enabled() == 0, "pilot=2 is refused");
    check(x3_battle_tools_read_argument("turns=12") == 1 && x3_battle_tools_turn_limit() == 12, "turns=12");
    check(x3_battle_tools_read_argument("turns=-1") == 1 && x3_battle_tools_turn_limit() == 12, "turns=-1 is refused");
    check(x3_battle_tools_read_argument("party=1+2+3") == 1, "party=1+2+3");
    check(x3_battle_tools_read_argument("level=50") == 1 && x3_battle_tools_level() == 50, "level=50");
    check(x3_battle_tools_read_argument("learn=1") == 1 && x3_battle_tools_learn() == 1, "learn=1");
    check(x3_battle_tools_read_argument("scene=7001") == 0, "a key of another tool is not the battle's");
    check(x3_battle_tools_read_argument("nothing") == 0, "no equals sign");
    check(x3_battle_tools_read_list("pilot=1,invincible=party,stock=1") == 1, "a list of keys");
    check(x3_battle_pilot_enabled() == 1 && x3_battle_tools_invincible() == X3_INVINCIBLE_PARTY,
          "the list's keys took");
    check(x3_battle_tools_read_list("pilot=1,bogus=3") == 0, "a list with a key that is not understood");
    check(x3_battle_tools_read_list("") == 1, "an empty list");

    check(x3_battle_tools_read_battle("14") == 1 && x3_battle_tools_battle_pending() == 14, "battle=14");
    check(x3_battle_tools_read_battle("0x20,pilot=0,quit=1") == 1 && x3_battle_tools_battle_pending() == 0x20 &&
              x3_battle_pilot_enabled() == 0,
          "battle= with its keys");
    check(x3_battle_tools_read_battle("401") == 0 && x3_battle_tools_battle_pending() == 0x20, "a formation past 400");
    check(x3_battle_tools_read_battle("0") == 0, "formation 0 does not exist");
    check(x3_battle_tools_read_battle("twelve") == 0, "a formation that is not a number");
    check(x3_battle_tools_read_battle("12;pilot=1") == 0, "a number followed by something else");

    x3_battle_tools_set_invincible(X3_INVINCIBLE_NONE);
    x3_battle_tools_set_ichigeki(0);
    x3_battle_tools_set_defeat(0);
    x3_battle_tools_set_stock(0);
    x3_battle_pilot_enable(0);
    check(x3_battle_tools_unit_at(0) == 0, "no unit outside a battle");
}

static void test_effect_probe(void) {
    check(x3_effect_probe_read("0x10032.0xA+0x154.1+10-12,wait=5,slot=9,gap=2,from=enemy") == 1, "a list of effects");
    check(x3_effect_probe_asked() && x3_effect_probe_count() == 5, "the list has five effects");
    check(x3_effect_probe_key(0) == 0x1003200A, "CATEGORY.EVENT is the effect key (the rain of the battles)");
    check(x3_effect_probe_key(1) == ((0x154 << 12) | 1), "a hexadecimal category");
    check(x3_effect_probe_key(2) == ((10 << 12) | 1) && x3_effect_probe_key(4) == ((12 << 12) | 1),
          "a range of categories");
    check(x3_effect_probe_key(5) == -1, "past the list");
    check(x3_effect_probe_read("77") == 1 && x3_effect_probe_count() == 1 && x3_effect_probe_key(0) == ((77 << 12) | 1),
          "a category alone is its event 1");
    check(x3_effect_probe_read("abc") == 0 && !x3_effect_probe_asked(), "text that is not a number");
    check(x3_effect_probe_read("0.1") == 0, "category 0 does not exist");
    check(x3_effect_probe_read("0x40000") == 0, "a category past the key's bits");
    check(x3_effect_probe_read("5.0x1000") == 0, "an event past twelve bits");
    check(x3_effect_probe_read("5-3") == 0, "a range that runs backwards");
    check(x3_effect_probe_read("5,slot=0") == 0, "a slot of no frames");
    check(x3_effect_probe_read("5,from=nobody") == 0, "a side that is not one");
    check(x3_effect_probe_read("5,quit=1") == 1, "quit=1");
    x3_effect_probe_reset();
    check(!x3_effect_probe_asked(), "the reset forgets the list");
}

static void test_pick_key(void) {
    static char model[64];
    const uint64_t address = (uint64_t)(uintptr_t)model;
    const uint64_t plain = (address << 16) ^ 7u;
    const uint64_t shadow = (address << 16) ^ 7u ^ 0x5000000000000000ull;

    check(x3_pick_key_matches(plain, model), "the key of a part of the model");
    check(x3_pick_key_matches(shadow, model), "the key of its shadow pass");
    check(!x3_pick_key_matches(plain, model + 16), "another model");
    check(!x3_pick_key_matches(plain, 0), "no model");
}

static void test_sound_probe(void) {
    check(x3_sound_probe_read("number,12") == 1 && x3_sound_probe_asked(), "a sound number");
    check(x3_sound_probe_read("number,12,2,60,reverb=100") == 1, "a sound number with mode, repeat and reverb");
    check(x3_sound_probe_read("number,12,repeat=30,reverb=0x400") == 1, "a sound number with named options");
    check(x3_sound_probe_read("number,0") == 0 && !x3_sound_probe_asked(), "sound number 0 does not exist");
    check(x3_sound_probe_read("number,280") == 0, "a sound number past the assign table");
    check(x3_sound_probe_read("number,12,5") == 0, "a layout mode past 4");
    check(x3_sound_probe_read("number,12,repeat=abc") == 0, "a repeat that is not a number");
    check(x3_sound_probe_read("number,12,bogus=1") == 0, "an unknown option on number");
    check(x3_sound_probe_read("bank,snd/dat/Master.dap") == 1 && x3_sound_probe_asked(), "a bank");
    check(x3_sound_probe_read("bank,snd/dat/Master.dap,16,30") == 1, "a bank with slot and frames");
    check(x3_sound_probe_read("bank,snd/dat/Master.dap,48") == 0 && !x3_sound_probe_asked(), "a slot past 47");
    check(x3_sound_probe_read("bank,snd/dat/Master.dap,16,0") == 0, "a bank sweep of no frames");
    check(x3_sound_probe_read("bank,") == 0, "a bank without a path");
    check(x3_sound_probe_read("music,bgm01") == 1, "a song");
    check(x3_sound_probe_read("music,bgm01,extra") == 0, "extra fields on music");
    check(x3_sound_probe_read("stream,snd/adx/bgm01.adx") == 1, "a stream");
    check(x3_sound_probe_read("movie,titlebg1") == 1, "a movie");
    check(x3_sound_probe_read("movie,") == 0, "a movie without a name");
    check(x3_sound_probe_read("bogus,1") == 0 && !x3_sound_probe_asked(), "a kind that is not one");
}

extern char *x3_srsBuildAssetName(char *name, int isLoaded);

static int write_marker(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f)
        return 0;
    fwrite(text, 1, strlen(text), f);
    fclose(f);
    return 1;
}

static int load_xc_sync(int key, char *buffer, size_t buffer_size) {
    XcLoadCommand cmd;
    memset(buffer, 0, buffer_size);
    x3_xglCdReset();
    x3_xglCdReadQueueClear();
    x3_xcBlockClear(&cmd);
    cmd.channel = 2;
    cmd.key = key;
    cmd.buffer = buffer;
    if (x3_xcLoadFile(&cmd) == 0)
        return 0;
    x3_xglCdWaitQueueDrain(3, 0, 0);
    return 1;
}

static void test_effect_package_fallback(const char *dir) {
    char p_cfdef_root[512], p_def_root[512], p_cfdef_jp[512], p_cfdef_us[512], p_ce999_root[512], p_ce999_jp[512];
    static char read_buf[4096];
    ZfsSystem *fs;

    snprintf(p_cfdef_root, sizeof(p_cfdef_root), "%s/x3_cfdef_root.esp", dir);
    snprintf(p_def_root, sizeof(p_def_root), "%s/x3_default_root.esp", dir);
    snprintf(p_cfdef_jp, sizeof(p_cfdef_jp), "%s/x3_cfdef_jp.esp", dir);
    snprintf(p_cfdef_us, sizeof(p_cfdef_us), "%s/x3_cfdef_us.esp", dir);
    snprintf(p_ce999_root, sizeof(p_ce999_root), "%s/x3_ce001_999_root.esd", dir);
    snprintf(p_ce999_jp, sizeof(p_ce999_jp), "%s/x3_ce001_999_jp.esd", dir);

    check(write_marker(p_cfdef_root, "CFDEF_ROOT"), "write cfdef_root");
    check(write_marker(p_def_root, "DEFAULT_ROOT"), "write default_root");
    check(write_marker(p_cfdef_jp, "CFDEF_JP"), "write cfdef_jp");
    check(write_marker(p_cfdef_us, "CFDEF_US"), "write cfdef_us");
    check(write_marker(p_ce999_root, "CE999_ROOT"), "write ce999_root");
    check(write_marker(p_ce999_jp, "CE999_JP"), "write ce999_jp");

    /* Japanese release with unlocalized ef\esp\cfdef.esp, ef\esp\default.esp, and ef\esd\ce000\ce001_999.esd. */
    fs = zfs_create(0);
    zfs_set_reads_complete_at_poll(fs, true);
    {
        const char *keys[] = {"ef\\esp\\cfdef.esp", "ef\\esp\\default.esp", "ef\\esd\\ce000\\ce001_999.esd"};
        const char *paths[] = {p_cfdef_root, p_def_root, p_ce999_root};
        check(zfs_mount_files(fs, keys, paths, 3, 1) == 0, "mount unlocalized jp effect files");
    }
    x3_files_set_system(fs);
    x3_release_set(X3_PROGRAM_JAPAN);
    check(load_xc_sync(0x04000002, read_buf, sizeof(read_buf)) == 1 && strcmp(read_buf, "CFDEF_ROOT") == 0,
          "JP falls back to ef\\esp\\cfdef.esp when ef\\esp\\jp\\cfdef.esp is absent");
    check(load_xc_sync(0x04000001, read_buf, sizeof(read_buf)) == 1 && strcmp(read_buf, "DEFAULT_ROOT") == 0,
          "JP falls back to ef\\esp\\default.esp when ef\\esp\\jp\\default.esp is absent");
    check(strcmp(x3_srsBuildAssetName("ce001_999.esd", 1), "ef\\esd\\ce000\\ce001_999.esd") == 0,
          "JP falls back to ef\\esd\\ce000\\ce001_999.esd when ef\\esd\\jp\\ce001_999.esd is absent");

    /* When localized jp copies exist, they take priority over unlocalized ones. */
    {
        const char *keys[] = {"ef\\esp\\jp\\cfdef.esp", "ef\\esd\\jp\\ce001_999.esd"};
        const char *paths[] = {p_cfdef_jp, p_ce999_jp};
        check(zfs_mount_files(fs, keys, paths, 2, 2) == 0, "mount localized jp effect files");
    }
    check(load_xc_sync(0x04000002, read_buf, sizeof(read_buf)) == 1 && strcmp(read_buf, "CFDEF_JP") == 0,
          "JP prefers ef\\esp\\jp\\cfdef.esp when present");
    check(strcmp(x3_srsBuildAssetName("ce001_999.esd", 1), "ef\\esd\\jp\\ce001_999.esd") == 0,
          "JP prefers ef\\esd\\jp\\ce001_999.esd when present");

    /* North American release loads ef\esp\us\cfdef.esp. */
    {
        const char *keys[] = {"ef\\esp\\us\\cfdef.esp"};
        const char *paths[] = {p_cfdef_us};
        check(zfs_mount_files(fs, keys, paths, 1, 3) == 0, "mount us effect file");
    }
    x3_release_set(X3_PROGRAM_NORTH_AMERICA);
    check(load_xc_sync(0x04000002, read_buf, sizeof(read_buf)) == 1 && strcmp(read_buf, "CFDEF_US") == 0,
          "NA loads ef\\esp\\us\\cfdef.esp");

    x3_files_set_system(0);
    zfs_destroy(fs);
    remove(p_cfdef_root);
    remove(p_def_root);
    remove(p_cfdef_jp);
    remove(p_cfdef_us);
    remove(p_ce999_root);
    remove(p_ce999_jp);
}

int main(int argc, char **argv) {
    test_report();
    test_tools();
    test_effect_probe();
    test_pick_key();
    test_sound_probe();
    test_effect_package_fallback(argc > 1 ? argv[1] : ".");
    if (failures)
        printf("%d checks failed\n", failures);
    return failures ? 1 : 0;
}
