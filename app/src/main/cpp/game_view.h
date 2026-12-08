#ifndef KNIGHT_FORGE_GAME_VIEW_H
#define KNIGHT_FORGE_GAME_VIEW_H

#include "chess_engine.h"

#include <stdbool.h>
#include <stddef.h>

#define VIEW_PROMOTION_NONE 0
#define VIEW_ROOM_CODE_CAPACITY 16
#define VIEW_MESSAGE_CAPACITY 96
#define VIEW_SERVER_URL_CAPACITY 192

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
    ChessStatus status;
    char room_code[VIEW_ROOM_CODE_CAPACITY];
    char message[VIEW_MESSAGE_CAPACITY];
    char server_url[VIEW_SERVER_URL_CAPACITY];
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
    VIEW_TAP_PROMOTE_QUEEN,
    VIEW_TAP_PROMOTE_ROOK,
    VIEW_TAP_PROMOTE_BISHOP,
    VIEW_TAP_PROMOTE_KNIGHT
} ViewTap;

bool view_initialize(void);
void view_destroy(void);
void view_render(const GameViewState *state, int width, int height);
ViewTap view_hit_test(float x, float y_from_top, int width, int height,
                      bool promotion_visible, int online_state);
int view_pick_square(float x, float y_from_top, int width, int height,
                     bool flipped);

#endif
