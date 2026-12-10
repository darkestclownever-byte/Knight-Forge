#ifndef KNIGHT_FORGE_CHESS_ENGINE_H
#define KNIGHT_FORGE_CHESS_ENGINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CHESS_BOARD_SQUARES 64
#define CHESS_MAX_MOVES 256

#define CHESS_WHITE 1
#define CHESS_BLACK (-1)

typedef enum {
    CHESS_EMPTY = 0,
    CHESS_PAWN = 1,
    CHESS_KNIGHT = 2,
    CHESS_BISHOP = 3,
    CHESS_ROOK = 4,
    CHESS_QUEEN = 5,
    CHESS_KING = 6
} ChessPieceType;

enum {
    CHESS_CASTLE_WHITE_KING = 1u << 0,
    CHESS_CASTLE_WHITE_QUEEN = 1u << 1,
    CHESS_CASTLE_BLACK_KING = 1u << 2,
    CHESS_CASTLE_BLACK_QUEEN = 1u << 3
};

enum {
    CHESS_MOVE_CAPTURE = 1u << 0,
    CHESS_MOVE_EN_PASSANT = 1u << 1,
    CHESS_MOVE_CASTLING = 1u << 2,
    CHESS_MOVE_PROMOTION = 1u << 3,
    CHESS_MOVE_DOUBLE_PAWN = 1u << 4
};

typedef struct {
    int8_t board[CHESS_BOARD_SQUARES];
    int8_t side_to_move;
    uint8_t castling_rights;
    int8_t en_passant_square;
    uint16_t halfmove_clock;
    uint16_t fullmove_number;
} ChessPosition;

typedef struct {
    uint8_t from;
    uint8_t to;
    int8_t promotion;
    uint8_t flags;
} ChessMove;

typedef enum {
    CHESS_STATUS_PLAYING = 0,
    CHESS_STATUS_CHECK,
    CHESS_STATUS_CHECKMATE,
    CHESS_STATUS_STALEMATE,
    CHESS_STATUS_DRAW_FIFTY_MOVE,
    CHESS_STATUS_DRAW_MATERIAL
} ChessStatus;

void chess_position_init(ChessPosition *position);
bool chess_position_from_fen(const char *fen, ChessPosition *position);
bool chess_position_to_fen(const ChessPosition *position, char *fen,
                           size_t capacity);
int chess_generate_legal_moves(const ChessPosition *position,
                               ChessMove *moves,
                               size_t capacity);
bool chess_apply_move(ChessPosition *position, ChessMove move);
bool chess_is_square_attacked(const ChessPosition *position, int square, int by_side);
bool chess_in_check(const ChessPosition *position, int side);
bool chess_has_insufficient_material(const ChessPosition *position);
bool chess_same_repetition_position(const ChessPosition *a, const ChessPosition *b);
ChessStatus chess_position_status(const ChessPosition *position);

#ifdef __cplusplus
}
#endif

#endif
