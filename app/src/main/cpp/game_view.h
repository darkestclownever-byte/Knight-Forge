#ifndef KNIGHT_FORGE_GAME_VIEW_H
#define KNIGHT_FORGE_GAME_VIEW_H

#include "chess_engine.h"

#include <stdbool.h>
#include <stddef.h>

#define VIEW_PROMOTION_NONE 0
#define VIEW_ROOM_CODE_CAPACITY 16
#define VIEW_MESSAGE_CAPACITY 96
#define VIEW_SERVER_URL_CAPACITY 192
#define VIEW_ACCOUNT_NAME_CAPACITY 25
#define VIEW_PUZZLE_ID_CAPACITY 64

enum {
    VIEW_SCREEN_MAIN = 0,
    VIEW_SCREEN_BOT_LEVELS,
    VIEW_SCREEN_ONLINE,
    VIEW_SCREEN_PUZZLES
};

typedef enum {
    ONLINE_LOBBY = 0,
    ONLINE_CONNECTING,
    ONLINE_WAITING,
    ONLINE_ACTIVE,
    ONLINE_FINISHED,
    ONLINE_ERROR
} OnlineGameState;

typedef struct {
    const ChessPosition *position;
    const ChessMove *legal_moves;
    size_t legal_move_count;
    int selected_square;
    int last_from;
    int last_to;
    int local_side;
    int result;
    int online_state;
    bool flipped;
    bool pending_promotion;
    bool move_pending;
    bool repetition_draw;
    bool voice_muted;
    bool voice_connected;
    bool voice_reconnecting;
    bool voice_disconnected;
    bool voice_unavailable;
    bool voice_permission_denied;
    bool voice_mic_unavailable;
    bool bot_game;
    bool bot_thinking;
    bool bot_ready;
    bool bot_failed;
    bool puzzle_game;
    bool puzzle_solved;
    int menu_screen;
    int bot_elo;
    int puzzle_rating;
    int puzzles_used;
    int puzzles_limit;
    ChessStatus status;
    char room_code[VIEW_ROOM_CODE_CAPACITY];
    char message[VIEW_MESSAGE_CAPACITY];
    char server_url[VIEW_SERVER_URL_CAPACITY];
    char account_username[VIEW_ACCOUNT_NAME_CAPACITY];
    char puzzle_id[VIEW_PUZZLE_ID_CAPACITY];
} GameViewState;

typedef enum {
    VIEW_TAP_NONE = 0,
    VIEW_TAP_CREATE_ROOM,
    VIEW_TAP_JOIN_ROOM,
    VIEW_TAP_QUICK_MATCH,
    VIEW_TAP_SERVER_SETTINGS,
    VIEW_TAP_CANCEL_SESSION,
    VIEW_TAP_LEAVE_SESSION,
    VIEW_TAP_FLIP,
    VIEW_TAP_SYNC,
    VIEW_TAP_VOICE,
    VIEW_TAP_PROMOTE_QUEEN,
    VIEW_TAP_PROMOTE_ROOK,
    VIEW_TAP_PROMOTE_BISHOP,
    VIEW_TAP_PROMOTE_KNIGHT,
    VIEW_TAP_BOT_MENU,
    VIEW_TAP_PUZZLES,
    VIEW_TAP_ONLINE,
    VIEW_TAP_ACCOUNT,
    VIEW_TAP_BACK,
    VIEW_TAP_BOT_1320,
    VIEW_TAP_BOT_1700,
    VIEW_TAP_BOT_2200,
    VIEW_TAP_BOT_2700,
    VIEW_TAP_BOT_3190,
    VIEW_TAP_PUZZLE_NEXT
} ViewTap;

bool view_initialize(void);
void view_destroy(void);
void view_render(const GameViewState *state, int width, int height);
ViewTap view_hit_test(float x, float y_from_top, int width, int height,
                      bool promotion_visible, const GameViewState *state);
int view_pick_square(float x, float y_from_top, int width, int height,
                     bool flipped);

#endif
