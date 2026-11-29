#pragma once
#include <stdint.h>
#include <stddef.h>

// MakerWorld creator stats, read by the board itself from api.bambulab.com
// (makerworld.com sits behind a bot wall; the app API host does not).
// Sign-in is Bambu's email-code login, so Google/Apple accounts work and no
// password ever reaches the board. Two modes, picked at sign-in:
//   public — keep only the user id; show downloads / prints
//   points — also keep the login token (90 days); add points, boosts
//            received and unread comments + replies
// prints = sum of printCount over every published model (no profile total exists).
// Comments: public, read per model from /v1/comment-service/commentandrating, only for
// models whose commentCount moved since the last look.
// Hardware: makerworld.cpp. Sim: boards/sim/makerworld_sim.cpp.

enum mw_link_t {
    MW_OFF = 0,        // never signed in
    MW_WAITING,        // signed in, waiting for Wi-Fi / first fetch
    MW_ONLINE,         // numbers are fresh
    MW_EXPIRED,        // token rejected: sign in again from the setup page
};

// Newest comment (or reply) someone else left on one of your models.
struct MwComment {
    bool     valid;
    bool     is_reply;       // a reply inside a thread, not a new top-level comment
    bool     answered;       // you already replied after it
    uint64_t design_id;
    uint64_t comment_id;     // top-level comment the thread hangs off (what a reply goes under)
    uint64_t item_id;        // this comment / reply itself
    int64_t  created;        // unix seconds
    char     author[32];
    char     model[48];      // model title
    char     text[200];      // UTF-8, cut on a character boundary
};

#define MW_REPLIES 3

enum mw_reply_t {
    MW_REPLY_NONE = 0,
    MW_REPLY_SENDING,
    MW_REPLY_SENT,
    MW_REPLY_FAILED,
    MW_REPLY_LIMIT,          // more than 3 in the last hour: not sent
    MW_REPLY_NEEDS_POINTS,   // public mode keeps no token, so it can't post
};

struct MakerWorldState {
    mw_link_t link;
    bool     has_data;       // at least one fetch landed
    bool     has_points;     // points mode (token kept)
    int      fans, likes, downloads;
    int      prints;         // successful prints of your models, all models summed
    int      points, boosts;  // boosts = total boosts ever received on your models
    int      new_comments;   // unread comments + replies only, not other notifications
    char     name[32];       // MakerWorld display name
    MwComment comment;       // newest comment needing an answer, else the newest one
    char     replies[MW_REPLIES][64];   // preset quick replies (setup page can change them)
    int      reply_state;    // mw_reply_t, for the last reply sent from the screen
    uint64_t reply_item;     // the comment that reply went to
    uint32_t avatar_seq;     // bumps when a new avatar image is ready
    uint32_t seq;            // bumps on every successful fetch
};

void makerworld_init(void);
// Avatar as ARGB8888 (w*h*4 bytes), or nullptr before the first download.
// The buffer stays valid until avatar_seq changes again.
const uint8_t* makerworld_avatar(int* w, int* h);
// Decode a PNG into an ARGB8888 buffer for makerworld_avatar(). Shared with the sim.
bool makerworld_set_avatar_png(const uint8_t* png, size_t len);
// Copy the latest state. Returns true when it changed since the previous call.
bool makerworld_get(MakerWorldState* out);
// Serial "mw {json}":
//   {"email":"a@b.c"}                 → Bambu emails a sign-in code
//   {"code":"123456","points":true}   → sign in with it; points=false keeps only the user id
//   {"off":true}                      → forget everything
//   {"replies":["a","b","c"]}         → set the quick replies (empty list = defaults)
// Network work happens on the MakerWorld task; results print as "mw: ..." lines.
bool makerworld_cmd(const char* json);
// Screen: post quick reply `preset` under state.comment. Only ever from a
// deliberate tap-then-confirm; never automatic. Rate-limited to 3 an hour.
void makerworld_send_reply(int preset);
