// Sim stand-in for makerworld.cpp: no network. SIM_MW="fans,likes,downloads[,points,boosts,comments]"
// fills the page (three numbers = public mode, six = points mode); unset = never signed in.
// SIM_MW_LINK=<n> forces a mw_link_t (e.g. 3 = token expired).
// SIM_MW_PRINTS=<n> sets the summed print count.
// SIM_MW_COMMENT="author|model|text" sets the newest comment (tap the envelope to open it).
// SIM_MW_NAME / SIM_MW_AVATAR=<png> set the display name and avatar.
#include "makerworld.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static MakerWorldState st = {};
static bool fresh = true;

void makerworld_init(void) {
    const char* v = getenv("SIM_MW");
    if (v) {
        int n = sscanf(v, "%d,%d,%d,%d,%d,%d", &st.fans, &st.likes, &st.downloads,
                       &st.points, &st.boosts, &st.new_comments);
        st.has_points = n == 6;
        st.has_data = n >= 3;
        st.link = MW_ONLINE;
        st.seq = 1;
    }
    if (getenv("SIM_MW_PRINTS")) st.prints = atoi(getenv("SIM_MW_PRINTS"));
    strcpy(st.name, getenv("SIM_MW_NAME") ? getenv("SIM_MW_NAME") : "Tinabuilds");
    const char* av = getenv("SIM_MW_AVATAR");   // path to a small PNG
    if (av) {
        FILE* f = fopen(av, "rb");
        if (f) {
            static unsigned char png[65536];
            size_t n = fread(png, 1, sizeof(png), f);
            fclose(f);
            if (makerworld_set_avatar_png(png, n)) st.avatar_seq = 1;
        }
    }
    const char* defaults[MW_REPLIES] = { "Thank you so much!", "Thanks! I'll look into it.", "Glad you like it!" };
    for (int i = 0; i < MW_REPLIES; i++) strcpy(st.replies[i], defaults[i]);
    const char* cm = getenv("SIM_MW_COMMENT");   // "author|model|text" fills the newest comment
    if (cm) {
        char buf[400];
        strncpy(buf, cm, sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = 0;
        char* a = strtok(buf, "|"); char* m = strtok(nullptr, "|"); char* t = strtok(nullptr, "");
        st.comment.valid = true;
        st.comment.item_id = 1;
        st.comment.created = 1764300000;
        strncpy(st.comment.author, a ? a : "", sizeof(st.comment.author) - 1);
        strncpy(st.comment.model, m ? m : "", sizeof(st.comment.model) - 1);
        strncpy(st.comment.text, t ? t : "", sizeof(st.comment.text) - 1);
    }
    const char* link = getenv("SIM_MW_LINK");
    if (link) st.link = (mw_link_t)atoi(link);
}

bool makerworld_get(MakerWorldState* out) {
    *out = st;
    bool changed = fresh;
    fresh = false;
    return changed;
}

bool makerworld_cmd(const char* json) { (void)json; return false; }

void makerworld_send_reply(int preset) {
    printf("[sim] mw: would reply \"%s\"\n", st.replies[preset]);
    st.reply_state = MW_REPLY_SENT;
    st.reply_item = st.comment.item_id;
    st.comment.answered = true;
    st.seq++;
    fresh = true;
}
