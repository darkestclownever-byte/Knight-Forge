#include "chess_engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAILED at %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static void play(ChessPosition *position, int from, int to, int promotion) {
    ChessMove move;
    memset(&move, 0, sizeof(move));
    move.from = (uint8_t)from;
    move.to = (uint8_t)to;
    move.promotion = (int8_t)promotion;
    CHECK(chess_apply_move(position, move));
}

static int count_moves_to(const ChessPosition *position, int from, int to) {
    ChessMove moves[CHESS_MAX_MOVES];
    const int count = chess_generate_legal_moves(position, moves, CHESS_MAX_MOVES);
    int found = 0;
    for (int i = 0; i < count; ++i) {
        if (moves[i].from == from && moves[i].to == to) {
            ++found;
        }
    }
    return found;
}

static uint64_t perft(ChessPosition *position, unsigned depth) {
    if (depth == 0u) {
        return 1u;
    }
    ChessMove moves[CHESS_MAX_MOVES];
    const int count = chess_generate_legal_moves(position, moves, CHESS_MAX_MOVES);
    uint64_t nodes = 0u;
    for (int i = 0; i < count; ++i) {
        ChessPosition next = *position;
        CHECK(chess_apply_move(&next, moves[i]));
        nodes += perft(&next, depth - 1u);
    }
    return nodes;
}

static void test_initial_position_perft(void) {
    ChessPosition position;
    chess_position_init(&position);
    CHECK(perft(&position, 4u) == UINT64_C(197281));
}

static void test_opening_and_rejected_move(void) {
    ChessPosition position;
    chess_position_init(&position);
    ChessMove moves[CHESS_MAX_MOVES];
    CHECK(chess_generate_legal_moves(&position, moves, CHESS_MAX_MOVES) == 20);

    ChessPosition unchanged = position;
    ChessMove illegal = {12, 36, 0, 0}; /* e2-e5 is not a legal pawn move. */
    CHECK(!chess_apply_move(&position, illegal));
    CHECK(memcmp(&position, &unchanged, sizeof(position)) == 0);

    play(&position, 12, 28, 0); /* e2-e4 */
    CHECK(position.side_to_move == CHESS_BLACK);
    CHECK(position.en_passant_square == 20); /* e3 */
    CHECK(chess_generate_legal_moves(&position, moves, CHESS_MAX_MOVES) == 20);
}

static void test_fen_parser(void) {
    ChessPosition generated;
    ChessPosition parsed;
    chess_position_init(&generated);
    play(&generated, 12, 28, 0);
    CHECK(chess_position_from_fen(
        "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 1",
        &parsed));
    CHECK(memcmp(&generated, &parsed, sizeof(parsed)) == 0);
    char serialized[128];
    CHECK(chess_position_to_fen(&parsed, serialized, sizeof(serialized)));
    CHECK(strcmp(serialized,
        "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 1") == 0);
    CHECK(!chess_position_to_fen(&parsed, serialized, 8u));

    CHECK(chess_position_from_fen(
        "rnbqkbnr/pp1pp3/6p1/2p1p3/5P2/2NB4/PPPP2PP/R1B1K1NR w KQkq - 0 8",
        &parsed));
    CHECK(parsed.side_to_move == CHESS_WHITE);
    CHECK(chess_generate_legal_moves(&parsed, (ChessMove[CHESS_MAX_MOVES]){0},
                                     CHESS_MAX_MOVES) > 0);
    const ChessPosition valid = parsed;
    CHECK(!chess_position_from_fen("8/8/8/8/8/8/8/8 w - - 0 1", &parsed));
    CHECK(memcmp(&valid, &parsed, sizeof(parsed)) == 0);
    CHECK(!chess_position_from_fen(
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR x KQkq - 0 1",
        &parsed));
}

static void test_castling(void) {
    ChessPosition position;
    chess_position_init(&position);
    play(&position, 12, 28, 0); /* e4 */
    play(&position, 52, 36, 0); /* ...e5 */
    play(&position, 6, 21, 0);  /* Nf3 */
    play(&position, 57, 42, 0); /* ...Nc6 */
    play(&position, 5, 26, 0);  /* Bc4 */
    play(&position, 62, 45, 0); /* ...Nf6 */
    CHECK(count_moves_to(&position, 4, 6) == 1);
    play(&position, 4, 6, 0);   /* O-O */
    CHECK(position.board[6] == CHESS_KING);
    CHECK(position.board[5] == CHESS_ROOK);
    CHECK(position.board[7] == CHESS_EMPTY);
    CHECK((position.castling_rights &
           (CHESS_CASTLE_WHITE_KING | CHESS_CASTLE_WHITE_QUEEN)) == 0u);

    ChessPosition attacked;
    memset(&attacked, 0, sizeof(attacked));
    attacked.board[4] = CHESS_KING;
    attacked.board[7] = CHESS_ROOK;
    attacked.board[56] = (int8_t)-CHESS_KING;
    attacked.board[61] = (int8_t)-CHESS_ROOK;
    attacked.side_to_move = CHESS_WHITE;
    attacked.castling_rights = CHESS_CASTLE_WHITE_KING;
    attacked.en_passant_square = -1;
    attacked.fullmove_number = 1;
    CHECK(chess_is_square_attacked(&attacked, 5, CHESS_BLACK));
    CHECK(count_moves_to(&attacked, 4, 6) == 0);
}

static void test_en_passant_and_promotion(void) {
    ChessPosition position;
    chess_position_init(&position);
    play(&position, 12, 28, 0); /* e4 */
    play(&position, 48, 40, 0); /* ...a6 */
    play(&position, 28, 36, 0); /* e5 */
    play(&position, 51, 35, 0); /* ...d5 */
    CHECK(position.en_passant_square == 43); /* d6 */
    CHECK(count_moves_to(&position, 36, 43) == 1);
    play(&position, 36, 43, 0); /* exd6 e.p. */
    CHECK(position.board[43] == CHESS_PAWN);
    CHECK(position.board[35] == CHESS_EMPTY);

    ChessPosition promotion;
    memset(&promotion, 0, sizeof(promotion));
    promotion.board[0] = CHESS_KING;
    promotion.board[63] = (int8_t)-CHESS_KING;
    promotion.board[48] = CHESS_PAWN;
    promotion.side_to_move = CHESS_WHITE;
    promotion.en_passant_square = -1;
    promotion.fullmove_number = 1;
    CHECK(count_moves_to(&promotion, 48, 56) == 4);
    play(&promotion, 48, 56, CHESS_QUEEN);
    CHECK(promotion.board[56] == CHESS_QUEEN);
}

static void test_checkmate_and_draw_rules(void) {
    ChessPosition position;
    chess_position_init(&position);
    play(&position, 13, 21, 0); /* f3 */
    play(&position, 52, 36, 0); /* ...e5 */
    play(&position, 14, 30, 0); /* g4 */
    play(&position, 59, 31, 0); /* ...Qh4# */
    CHECK(chess_in_check(&position, CHESS_WHITE));
    CHECK(chess_position_status(&position) == CHESS_STATUS_CHECKMATE);

    ChessPosition quiet;
    memset(&quiet, 0, sizeof(quiet));
    quiet.board[4] = CHESS_KING;
    quiet.board[60] = (int8_t)-CHESS_KING;
    quiet.board[0] = CHESS_ROOK;
    quiet.side_to_move = CHESS_WHITE;
    quiet.en_passant_square = -1;
    quiet.halfmove_clock = 99;
    quiet.fullmove_number = 1;
    play(&quiet, 0, 8, 0);
    CHECK(chess_position_status(&quiet) == CHESS_STATUS_DRAW_FIFTY_MOVE);

    ChessPosition bare_kings;
    memset(&bare_kings, 0, sizeof(bare_kings));
    bare_kings.board[4] = CHESS_KING;
    bare_kings.board[60] = (int8_t)-CHESS_KING;
    bare_kings.side_to_move = CHESS_WHITE;
    bare_kings.en_passant_square = -1;
    bare_kings.fullmove_number = 1;
    CHECK(chess_has_insufficient_material(&bare_kings));
    CHECK(chess_position_status(&bare_kings) == CHESS_STATUS_DRAW_MATERIAL);
}

static void test_repetition_key(void) {
    ChessPosition a;
    ChessPosition b;
    chess_position_init(&a);
    b = a;
    CHECK(chess_same_repetition_position(&a, &b));
    b.halfmove_clock = 42;
    b.fullmove_number = 17;
    CHECK(chess_same_repetition_position(&a, &b));
    b.castling_rights = 0;
    CHECK(!chess_same_repetition_position(&a, &b));
}

int main(void) {
    test_initial_position_perft();
    test_opening_and_rejected_move();
    test_fen_parser();
    test_castling();
    test_en_passant_and_promotion();
    test_checkmate_and_draw_rules();
    test_repetition_key();
    puts("Knight Forge chess engine tests: all passed");
    return EXIT_SUCCESS;
}
