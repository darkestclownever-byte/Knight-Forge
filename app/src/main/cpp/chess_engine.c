#include "chess_engine.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

#define PIECE_SIDE(piece) ((piece) > 0 ? CHESS_WHITE : CHESS_BLACK)
#define PIECE_TYPE(piece) ((piece) < 0 ? -(piece) : (piece))

static bool square_is_valid(int square) {
    return square >= 0 && square < CHESS_BOARD_SQUARES;
}

static int file_of(int square) {
    return square & 7;
}

static int rank_of(int square) {
    return square >> 3;
}

static int find_king(const ChessPosition *position, int side) {
    if (position == NULL || (side != CHESS_WHITE && side != CHESS_BLACK)) {
        return -1;
    }
    const int8_t king = (int8_t)(side * CHESS_KING);
    for (int square = 0; square < CHESS_BOARD_SQUARES; ++square) {
        if (position->board[square] == king) {
            return square;
        }
    }
    return -1;
}

static void add_move(ChessMove *moves,
                     int *count,
                     int from,
                     int to,
                     int promotion,
                     unsigned flags) {
    if (moves == NULL || count == NULL || *count < 0 || *count >= CHESS_MAX_MOVES ||
        !square_is_valid(from) || !square_is_valid(to)) {
        return;
    }
    ChessMove move;
    move.from = (uint8_t)from;
    move.to = (uint8_t)to;
    move.promotion = (int8_t)promotion;
    move.flags = (uint8_t)flags;
    moves[*count] = move;
    ++(*count);
}

static void add_pawn_move(ChessMove *moves,
                          int *count,
                          int from,
                          int to,
                          int side,
                          unsigned flags) {
    const int promotion_rank = side == CHESS_WHITE ? 7 : 0;
    if (rank_of(to) == promotion_rank) {
        add_move(moves, count, from, to, CHESS_QUEEN,
                 flags | CHESS_MOVE_PROMOTION);
        add_move(moves, count, from, to, CHESS_ROOK,
                 flags | CHESS_MOVE_PROMOTION);
        add_move(moves, count, from, to, CHESS_BISHOP,
                 flags | CHESS_MOVE_PROMOTION);
        add_move(moves, count, from, to, CHESS_KNIGHT,
                 flags | CHESS_MOVE_PROMOTION);
    } else {
        add_move(moves, count, from, to, 0, flags);
    }
}

bool chess_is_square_attacked(const ChessPosition *position, int square, int by_side) {
    if (position == NULL || !square_is_valid(square) ||
        (by_side != CHESS_WHITE && by_side != CHESS_BLACK)) {
        return false;
    }

    const int target_file = file_of(square);
    const int target_rank = rank_of(square);

    /* A pawn attacks one rank forward from its own point of view. */
    const int pawn_source_rank = target_rank - by_side;
    if (pawn_source_rank >= 0 && pawn_source_rank < 8) {
        for (int file_delta = -1; file_delta <= 1; file_delta += 2) {
            const int source_file = target_file + file_delta;
            if (source_file < 0 || source_file > 7) {
                continue;
            }
            const int source = pawn_source_rank * 8 + source_file;
            if (position->board[source] == by_side * CHESS_PAWN) {
                return true;
            }
        }
    }

    static const int knight_offsets[8][2] = {
        {1, 2}, {2, 1}, {2, -1}, {1, -2},
        {-1, -2}, {-2, -1}, {-2, 1}, {-1, 2}
    };
    for (size_t i = 0; i < sizeof(knight_offsets) / sizeof(knight_offsets[0]); ++i) {
        const int file = target_file + knight_offsets[i][0];
        const int rank = target_rank + knight_offsets[i][1];
        if (file >= 0 && file < 8 && rank >= 0 && rank < 8 &&
            position->board[rank * 8 + file] == by_side * CHESS_KNIGHT) {
            return true;
        }
    }

    for (int rank_delta = -1; rank_delta <= 1; ++rank_delta) {
        for (int file_delta = -1; file_delta <= 1; ++file_delta) {
            if (file_delta == 0 && rank_delta == 0) {
                continue;
            }
            const int file = target_file + file_delta;
            const int rank = target_rank + rank_delta;
            if (file >= 0 && file < 8 && rank >= 0 && rank < 8 &&
                position->board[rank * 8 + file] == by_side * CHESS_KING) {
                return true;
            }
        }
    }

    static const int ray_directions[8][2] = {
        {1, 0}, {-1, 0}, {0, 1}, {0, -1},
        {1, 1}, {1, -1}, {-1, 1}, {-1, -1}
    };
    for (size_t direction = 0;
         direction < sizeof(ray_directions) / sizeof(ray_directions[0]);
         ++direction) {
        const int file_delta = ray_directions[direction][0];
        const int rank_delta = ray_directions[direction][1];
        const bool diagonal = file_delta != 0 && rank_delta != 0;
        int file = target_file + file_delta;
        int rank = target_rank + rank_delta;
        while (file >= 0 && file < 8 && rank >= 0 && rank < 8) {
            const int piece = position->board[rank * 8 + file];
            if (piece != CHESS_EMPTY) {
                if (PIECE_SIDE(piece) == by_side) {
                    const int type = PIECE_TYPE(piece);
                    if (type == CHESS_QUEEN ||
                        (diagonal && type == CHESS_BISHOP) ||
                        (!diagonal && type == CHESS_ROOK)) {
                        return true;
                    }
                }
                break;
            }
            file += file_delta;
            rank += rank_delta;
        }
    }
    return false;
}

bool chess_in_check(const ChessPosition *position, int side) {
    const int king_square = find_king(position, side);
    if (king_square < 0) {
        return true;
    }
    return chess_is_square_attacked(position, king_square, -side);
}

static bool can_castle(const ChessPosition *position,
                       int side,
                       bool king_side,
                       ChessMove *moves,
                       int *count) {
    const int king_from = side == CHESS_WHITE ? 4 : 60;
    const int rook_from = side == CHESS_WHITE
        ? (king_side ? 7 : 0)
        : (king_side ? 63 : 56);
    const unsigned right = side == CHESS_WHITE
        ? (king_side ? CHESS_CASTLE_WHITE_KING : CHESS_CASTLE_WHITE_QUEEN)
        : (king_side ? CHESS_CASTLE_BLACK_KING : CHESS_CASTLE_BLACK_QUEEN);
    const int rook = side * CHESS_ROOK;

    if ((position->castling_rights & right) == 0u ||
        position->board[king_from] != side * CHESS_KING ||
        position->board[rook_from] != rook ||
        chess_is_square_attacked(position, king_from, -side)) {
        return false;
    }

    const int transit = king_side ? king_from + 1 : king_from - 1;
    const int destination = king_side ? king_from + 2 : king_from - 2;
    if (position->board[transit] != CHESS_EMPTY ||
        position->board[destination] != CHESS_EMPTY ||
        chess_is_square_attacked(position, transit, -side) ||
        chess_is_square_attacked(position, destination, -side)) {
        return false;
    }
    if (!king_side) {
        const int extra_empty = king_from - 3;
        if (position->board[extra_empty] != CHESS_EMPTY) {
            return false;
        }
    }

    add_move(moves, count, king_from, destination, 0, CHESS_MOVE_CASTLING);
    return true;
}

static int generate_pseudo_legal_moves(const ChessPosition *position,
                                       ChessMove *moves) {
    if (position == NULL || moves == NULL ||
        (position->side_to_move != CHESS_WHITE &&
         position->side_to_move != CHESS_BLACK)) {
        return 0;
    }

    const int side = position->side_to_move;
    int count = 0;

    for (int from = 0; from < CHESS_BOARD_SQUARES && count < CHESS_MAX_MOVES; ++from) {
        const int piece = position->board[from];
        if (piece == CHESS_EMPTY || PIECE_SIDE(piece) != side) {
            continue;
        }

        const int type = PIECE_TYPE(piece);
        const int from_file = file_of(from);
        const int from_rank = rank_of(from);

        if (type == CHESS_PAWN) {
            const int direction = side == CHESS_WHITE ? 1 : -1;
            const int start_rank = side == CHESS_WHITE ? 1 : 6;
            const int one_rank = from_rank + direction;
            if (one_rank >= 0 && one_rank < 8) {
                const int one_step = one_rank * 8 + from_file;
                if (position->board[one_step] == CHESS_EMPTY) {
                    add_pawn_move(moves, &count, from, one_step, side, 0u);
                    const int two_rank = from_rank + 2 * direction;
                    if (from_rank == start_rank && two_rank >= 0 && two_rank < 8) {
                        const int two_step = two_rank * 8 + from_file;
                        if (position->board[two_step] == CHESS_EMPTY) {
                            add_move(moves, &count, from, two_step, 0,
                                     CHESS_MOVE_DOUBLE_PAWN);
                        }
                    }
                }

                for (int file_delta = -1; file_delta <= 1; file_delta += 2) {
                    const int target_file = from_file + file_delta;
                    if (target_file < 0 || target_file > 7) {
                        continue;
                    }
                    const int target = one_rank * 8 + target_file;
                    const int target_piece = position->board[target];
                    if (target_piece != CHESS_EMPTY &&
                        PIECE_SIDE(target_piece) != side &&
                        PIECE_TYPE(target_piece) != CHESS_KING) {
                        add_pawn_move(moves, &count, from, target, side,
                                      CHESS_MOVE_CAPTURE);
                    } else if (target_piece == CHESS_EMPTY &&
                               position->en_passant_square == target) {
                        const int captured_square = target - direction * 8;
                        if (square_is_valid(captured_square) &&
                            position->board[captured_square] == -side * CHESS_PAWN) {
                            add_move(moves, &count, from, target, 0,
                                     CHESS_MOVE_CAPTURE | CHESS_MOVE_EN_PASSANT);
                        }
                    }
                }
            }
            continue;
        }

        if (type == CHESS_KNIGHT) {
            static const int offsets[8][2] = {
                {1, 2}, {2, 1}, {2, -1}, {1, -2},
                {-1, -2}, {-2, -1}, {-2, 1}, {-1, 2}
            };
            for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
                const int file = from_file + offsets[i][0];
                const int rank = from_rank + offsets[i][1];
                if (file < 0 || file > 7 || rank < 0 || rank > 7) {
                    continue;
                }
                const int to = rank * 8 + file;
                const int target_piece = position->board[to];
                if (target_piece == CHESS_EMPTY ||
                    (PIECE_SIDE(target_piece) != side &&
                     PIECE_TYPE(target_piece) != CHESS_KING)) {
                    add_move(moves, &count, from, to, 0,
                             target_piece == CHESS_EMPTY ? 0u : CHESS_MOVE_CAPTURE);
                }
            }
            continue;
        }

        if (type == CHESS_KING) {
            for (int rank_delta = -1; rank_delta <= 1; ++rank_delta) {
                for (int file_delta = -1; file_delta <= 1; ++file_delta) {
                    if (file_delta == 0 && rank_delta == 0) {
                        continue;
                    }
                    const int file = from_file + file_delta;
                    const int rank = from_rank + rank_delta;
                    if (file < 0 || file > 7 || rank < 0 || rank > 7) {
                        continue;
                    }
                    const int to = rank * 8 + file;
                    const int target_piece = position->board[to];
                    if (target_piece == CHESS_EMPTY ||
                        (PIECE_SIDE(target_piece) != side &&
                         PIECE_TYPE(target_piece) != CHESS_KING)) {
                        add_move(moves, &count, from, to, 0,
                                 target_piece == CHESS_EMPTY ? 0u : CHESS_MOVE_CAPTURE);
                    }
                }
            }
            const int home_square = side == CHESS_WHITE ? 4 : 60;
            if (from == home_square) {
                (void)can_castle(position, side, true, moves, &count);
                (void)can_castle(position, side, false, moves, &count);
            }
            continue;
        }

        static const int ray_directions[8][2] = {
            {1, 0}, {-1, 0}, {0, 1}, {0, -1},
            {1, 1}, {1, -1}, {-1, 1}, {-1, -1}
        };
        for (size_t direction = 0;
             direction < sizeof(ray_directions) / sizeof(ray_directions[0]);
             ++direction) {
            const bool diagonal = ray_directions[direction][0] != 0 &&
                                  ray_directions[direction][1] != 0;
            if (type == CHESS_BISHOP && !diagonal) {
                continue;
            }
            if (type == CHESS_ROOK && diagonal) {
                continue;
            }
            if (type != CHESS_BISHOP && type != CHESS_ROOK && type != CHESS_QUEEN) {
                continue;
            }

            int file = from_file + ray_directions[direction][0];
            int rank = from_rank + ray_directions[direction][1];
            while (file >= 0 && file < 8 && rank >= 0 && rank < 8) {
                const int to = rank * 8 + file;
                const int target_piece = position->board[to];
                if (target_piece == CHESS_EMPTY) {
                    add_move(moves, &count, from, to, 0, 0u);
                } else {
                    if (PIECE_SIDE(target_piece) != side &&
                        PIECE_TYPE(target_piece) != CHESS_KING) {
                        add_move(moves, &count, from, to, 0, CHESS_MOVE_CAPTURE);
                    }
                    break;
                }
                file += ray_directions[direction][0];
                rank += ray_directions[direction][1];
            }
        }
    }
    return count;
}

static void clear_castling_right_for_rook_square(ChessPosition *position,
                                                int square,
                                                int rook_side) {
    if (rook_side == CHESS_WHITE) {
        if (square == 0) {
            position->castling_rights &= (uint8_t)~CHESS_CASTLE_WHITE_QUEEN;
        } else if (square == 7) {
            position->castling_rights &= (uint8_t)~CHESS_CASTLE_WHITE_KING;
        }
    } else {
        if (square == 56) {
            position->castling_rights &= (uint8_t)~CHESS_CASTLE_BLACK_QUEEN;
        } else if (square == 63) {
            position->castling_rights &= (uint8_t)~CHESS_CASTLE_BLACK_KING;
        }
    }
}

static void apply_unchecked(ChessPosition *position, ChessMove move) {
    const int from = move.from;
    const int to = move.to;
    const int side = position->side_to_move;
    const int moving_piece = position->board[from];
    const int moving_type = PIECE_TYPE(moving_piece);
    const bool en_passant = (move.flags & CHESS_MOVE_EN_PASSANT) != 0u;
    const int captured_square = en_passant ? to - side * 8 : to;
    const int captured_piece = position->board[captured_square];
    const bool is_capture = captured_piece != CHESS_EMPTY;

    if (moving_type == CHESS_KING) {
        if (side == CHESS_WHITE) {
            position->castling_rights &= (uint8_t)~(CHESS_CASTLE_WHITE_KING |
                                                   CHESS_CASTLE_WHITE_QUEEN);
        } else {
            position->castling_rights &= (uint8_t)~(CHESS_CASTLE_BLACK_KING |
                                                   CHESS_CASTLE_BLACK_QUEEN);
        }
    } else if (moving_type == CHESS_ROOK) {
        clear_castling_right_for_rook_square(position, from, side);
    }
    if (PIECE_TYPE(captured_piece) == CHESS_ROOK && captured_piece != CHESS_EMPTY) {
        clear_castling_right_for_rook_square(position, captured_square,
                                             PIECE_SIDE(captured_piece));
    }

    position->board[from] = CHESS_EMPTY;
    position->board[captured_square] = CHESS_EMPTY;
    position->board[to] = move.promotion != 0
        ? (int8_t)(side * move.promotion)
        : (int8_t)moving_piece;

    if ((move.flags & CHESS_MOVE_CASTLING) != 0u) {
        if (to == 6) {
            position->board[5] = position->board[7];
            position->board[7] = CHESS_EMPTY;
        } else if (to == 2) {
            position->board[3] = position->board[0];
            position->board[0] = CHESS_EMPTY;
        } else if (to == 62) {
            position->board[61] = position->board[63];
            position->board[63] = CHESS_EMPTY;
        } else if (to == 58) {
            position->board[59] = position->board[56];
            position->board[56] = CHESS_EMPTY;
        }
    }

    position->en_passant_square = -1;
    if (moving_type == CHESS_PAWN && (move.flags & CHESS_MOVE_DOUBLE_PAWN) != 0u) {
        position->en_passant_square = (int8_t)((from + to) / 2);
    }

    if (moving_type == CHESS_PAWN || is_capture) {
        position->halfmove_clock = 0;
    } else if (position->halfmove_clock < UINT16_MAX) {
        ++position->halfmove_clock;
    }
    if (side == CHESS_BLACK && position->fullmove_number < UINT16_MAX) {
        ++position->fullmove_number;
    }
    position->side_to_move = (int8_t)-side;
}

void chess_position_init(ChessPosition *position) {
    if (position == NULL) {
        return;
    }
    memset(position, 0, sizeof(*position));
    static const int8_t back_rank[8] = {
        CHESS_ROOK, CHESS_KNIGHT, CHESS_BISHOP, CHESS_QUEEN,
        CHESS_KING, CHESS_BISHOP, CHESS_KNIGHT, CHESS_ROOK
    };
    for (int file = 0; file < 8; ++file) {
        position->board[file] = back_rank[file];
        position->board[8 + file] = CHESS_PAWN;
        position->board[48 + file] = (int8_t)-CHESS_PAWN;
        position->board[56 + file] = (int8_t)-back_rank[file];
    }
    position->side_to_move = CHESS_WHITE;
    position->castling_rights = CHESS_CASTLE_WHITE_KING |
                                CHESS_CASTLE_WHITE_QUEEN |
                                CHESS_CASTLE_BLACK_KING |
                                CHESS_CASTLE_BLACK_QUEEN;
    position->en_passant_square = -1;
    position->halfmove_clock = 0;
    position->fullmove_number = 1;
}

static bool fen_next_field(const char **cursor, char *field, size_t capacity) {
    if (cursor == NULL || *cursor == NULL || field == NULL || capacity == 0u) {
        return false;
    }
    while (**cursor == ' ') {
        ++*cursor;
    }
    if (**cursor == '\0') {
        return false;
    }
    size_t length = 0u;
    while (**cursor != '\0' && **cursor != ' ') {
        if (length + 1u >= capacity) {
            return false;
        }
        field[length++] = **cursor;
        ++*cursor;
    }
    field[length] = '\0';
    return length > 0u;
}

static bool fen_parse_decimal(const char *text, int minimum, int maximum,
                              int *value) {
    if (text == NULL || *text == '\0' || value == NULL ||
        minimum < 0 || maximum < minimum) {
        return false;
    }
    int parsed = 0;
    for (const char *cursor = text; *cursor != '\0'; ++cursor) {
        if (*cursor < '0' || *cursor > '9') {
            return false;
        }
        const int digit = *cursor - '0';
        if (parsed > (maximum - digit) / 10) {
            return false;
        }
        parsed = parsed * 10 + digit;
    }
    if (parsed < minimum || parsed > maximum) {
        return false;
    }
    *value = parsed;
    return true;
}

static int fen_piece_from_char(char value) {
    int type = CHESS_EMPTY;
    switch (value) {
        case 'P': case 'p': type = CHESS_PAWN; break;
        case 'N': case 'n': type = CHESS_KNIGHT; break;
        case 'B': case 'b': type = CHESS_BISHOP; break;
        case 'R': case 'r': type = CHESS_ROOK; break;
        case 'Q': case 'q': type = CHESS_QUEEN; break;
        case 'K': case 'k': type = CHESS_KING; break;
        default: return CHESS_EMPTY;
    }
    return value >= 'A' && value <= 'Z' ? type : -type;
}

bool chess_position_from_fen(const char *fen, ChessPosition *position) {
    if (fen == NULL || position == NULL) {
        return false;
    }
    char fields[6][128];
    const char *cursor = fen;
    for (size_t i = 0u; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        if (!fen_next_field(&cursor, fields[i], sizeof(fields[i]))) {
            return false;
        }
    }
    while (*cursor == ' ') {
        ++cursor;
    }
    if (*cursor != '\0') {
        return false;
    }

    ChessPosition parsed;
    memset(&parsed, 0, sizeof(parsed));
    parsed.en_passant_square = -1;
    parsed.fullmove_number = 1u;

    int rank = 7;
    int file = 0;
    for (const char *square = fields[0]; *square != '\0'; ++square) {
        if (*square == '/') {
            if (file != 8 || rank <= 0) {
                return false;
            }
            --rank;
            file = 0;
        } else if (*square >= '1' && *square <= '8') {
            file += *square - '0';
            if (file > 8) {
                return false;
            }
        } else {
            const int piece = fen_piece_from_char(*square);
            if (piece == CHESS_EMPTY || file >= 8 || rank < 0) {
                return false;
            }
            parsed.board[rank * 8 + file] = (int8_t)piece;
            ++file;
        }
    }
    if (rank != 0 || file != 8) {
        return false;
    }

    if (strcmp(fields[1], "w") == 0) {
        parsed.side_to_move = CHESS_WHITE;
    } else if (strcmp(fields[1], "b") == 0) {
        parsed.side_to_move = CHESS_BLACK;
    } else {
        return false;
    }

    if (strcmp(fields[2], "-") != 0) {
        for (const char *right = fields[2]; *right != '\0'; ++right) {
            uint8_t bit = 0u;
            switch (*right) {
                case 'K': bit = CHESS_CASTLE_WHITE_KING; break;
                case 'Q': bit = CHESS_CASTLE_WHITE_QUEEN; break;
                case 'k': bit = CHESS_CASTLE_BLACK_KING; break;
                case 'q': bit = CHESS_CASTLE_BLACK_QUEEN; break;
                default: return false;
            }
            if ((parsed.castling_rights & bit) != 0u) {
                return false;
            }
            parsed.castling_rights |= bit;
        }
    }

    if (strcmp(fields[3], "-") != 0) {
        if (strlen(fields[3]) != 2u || fields[3][0] < 'a' || fields[3][0] > 'h' ||
            (fields[3][1] != '3' && fields[3][1] != '6')) {
            return false;
        }
        parsed.en_passant_square = (int8_t)((fields[3][1] - '1') * 8 +
                                             fields[3][0] - 'a');
    }

    int halfmove = 0;
    int fullmove = 0;
    if (!fen_parse_decimal(fields[4], 0, UINT16_MAX, &halfmove) ||
        !fen_parse_decimal(fields[5], 1, UINT16_MAX, &fullmove)) {
        return false;
    }
    parsed.halfmove_clock = (uint16_t)halfmove;
    parsed.fullmove_number = (uint16_t)fullmove;

    int white_kings = 0;
    int black_kings = 0;
    for (int square = 0; square < CHESS_BOARD_SQUARES; ++square) {
        if (parsed.board[square] == CHESS_KING) {
            ++white_kings;
        } else if (parsed.board[square] == -CHESS_KING) {
            ++black_kings;
        }
    }
    if (white_kings != 1 || black_kings != 1) {
        return false;
    }
    *position = parsed;
    return true;
}

bool chess_position_to_fen(const ChessPosition *position, char *fen,
                           size_t capacity) {
    if (position == NULL || fen == NULL || capacity == 0u ||
        (position->side_to_move != CHESS_WHITE &&
         position->side_to_move != CHESS_BLACK) ||
        position->en_passant_square < -1 ||
        position->en_passant_square >= CHESS_BOARD_SQUARES) {
        return false;
    }
    static const char pieces[] = " PNBRQK";
    size_t used = 0u;
    for (int rank = 7; rank >= 0; --rank) {
        int empty = 0;
        for (int file = 0; file < 8; ++file) {
            const int piece = position->board[rank * 8 + file];
            if (piece == CHESS_EMPTY) {
                ++empty;
                continue;
            }
            if (piece < -CHESS_KING || piece > CHESS_KING) {
                return false;
            }
            if (empty > 0) {
                if (used + 1u >= capacity) {
                    return false;
                }
                fen[used++] = (char)('0' + empty);
                empty = 0;
            }
            char symbol = pieces[piece < 0 ? -piece : piece];
            if (piece < 0) {
                symbol = (char)(symbol + ('a' - 'A'));
            }
            if (used + 1u >= capacity) {
                return false;
            }
            fen[used++] = symbol;
        }
        if (empty > 0) {
            if (used + 1u >= capacity) {
                return false;
            }
            fen[used++] = (char)('0' + empty);
        }
        if (rank > 0) {
            if (used + 1u >= capacity) {
                return false;
            }
            fen[used++] = '/';
        }
    }
    const char *side = position->side_to_move == CHESS_WHITE ? "w" : "b";
    if (used + 3u >= capacity) {
        return false;
    }
    fen[used++] = ' ';
    fen[used++] = side[0];
    fen[used++] = ' ';
    if (position->castling_rights == 0u) {
        fen[used++] = '-';
    } else {
        if ((position->castling_rights & CHESS_CASTLE_WHITE_KING) != 0u) {
            if (used + 1u >= capacity) return false;
            fen[used++] = 'K';
        }
        if ((position->castling_rights & CHESS_CASTLE_WHITE_QUEEN) != 0u) {
            if (used + 1u >= capacity) return false;
            fen[used++] = 'Q';
        }
        if ((position->castling_rights & CHESS_CASTLE_BLACK_KING) != 0u) {
            if (used + 1u >= capacity) return false;
            fen[used++] = 'k';
        }
        if ((position->castling_rights & CHESS_CASTLE_BLACK_QUEEN) != 0u) {
            if (used + 1u >= capacity) return false;
            fen[used++] = 'q';
        }
    }
    if (used + 1u >= capacity) {
        return false;
    }
    fen[used++] = ' ';
    if (position->en_passant_square < 0) {
        if (used + 1u >= capacity) {
            return false;
        }
        fen[used++] = '-';
    } else {
        if (used + 2u >= capacity) {
            return false;
        }
        fen[used++] = (char)('a' + (position->en_passant_square & 7));
        fen[used++] = (char)('1' + (position->en_passant_square >> 3));
    }
    const int result = snprintf(fen + used, capacity - used, " %u %u",
                                (unsigned)position->halfmove_clock,
                                (unsigned)position->fullmove_number);
    if (result < 0 || (size_t)result >= capacity - used) {
        fen[0] = '\0';
        return false;
    }
    return true;
}

int chess_generate_legal_moves(const ChessPosition *position,
                               ChessMove *moves,
                               size_t capacity) {
    if (position == NULL || moves == NULL || capacity == 0u ||
        (position->side_to_move != CHESS_WHITE &&
         position->side_to_move != CHESS_BLACK)) {
        return 0;
    }
    if (capacity > CHESS_MAX_MOVES) {
        capacity = CHESS_MAX_MOVES;
    }

    ChessMove candidates[CHESS_MAX_MOVES];
    const int candidate_count = generate_pseudo_legal_moves(position, candidates);
    int legal_count = 0;
    for (int i = 0; i < candidate_count && (size_t)legal_count < capacity; ++i) {
        ChessPosition next = *position;
        apply_unchecked(&next, candidates[i]);
        const int king_square = find_king(&next, position->side_to_move);
        if (king_square >= 0 &&
            !chess_is_square_attacked(&next, king_square, -position->side_to_move)) {
            moves[legal_count] = candidates[i];
            ++legal_count;
        }
    }
    return legal_count;
}

bool chess_apply_move(ChessPosition *position, ChessMove move) {
    if (position == NULL || !square_is_valid(move.from) ||
        !square_is_valid(move.to)) {
        return false;
    }
    ChessMove legal_moves[CHESS_MAX_MOVES];
    const int legal_count = chess_generate_legal_moves(
        position, legal_moves, CHESS_MAX_MOVES);
    for (int i = 0; i < legal_count; ++i) {
        if (legal_moves[i].from == move.from && legal_moves[i].to == move.to &&
            legal_moves[i].promotion == move.promotion) {
            apply_unchecked(position, legal_moves[i]);
            return true;
        }
    }
    return false;
}

bool chess_has_insufficient_material(const ChessPosition *position) {
    if (position == NULL) {
        return false;
    }
    int minor_count = 0;
    int knight_count = 0;
    int bishop_count = 0;
    int bishop_square_color = -1;
    bool all_bishops_same_color = true;

    for (int square = 0; square < CHESS_BOARD_SQUARES; ++square) {
        const int piece = position->board[square];
        if (piece == CHESS_EMPTY || PIECE_TYPE(piece) == CHESS_KING) {
            continue;
        }
        const int type = PIECE_TYPE(piece);
        if (type == CHESS_PAWN || type == CHESS_ROOK || type == CHESS_QUEEN) {
            return false;
        }
        if (type == CHESS_KNIGHT) {
            ++knight_count;
            ++minor_count;
        } else if (type == CHESS_BISHOP) {
            const int color = (file_of(square) + rank_of(square)) & 1;
            if (bishop_square_color < 0) {
                bishop_square_color = color;
            } else if (bishop_square_color != color) {
                all_bishops_same_color = false;
            }
            ++bishop_count;
            ++minor_count;
        } else {
            return false;
        }
    }

    if (minor_count <= 1) {
        return true;
    }
    return knight_count == 0 && bishop_count > 0 && all_bishops_same_color;
}

bool chess_same_repetition_position(const ChessPosition *a, const ChessPosition *b) {
    if (a == NULL || b == NULL) {
        return false;
    }
    return a->side_to_move == b->side_to_move &&
           a->castling_rights == b->castling_rights &&
           a->en_passant_square == b->en_passant_square &&
           memcmp(a->board, b->board, sizeof(a->board)) == 0;
}

ChessStatus chess_position_status(const ChessPosition *position) {
    if (position == NULL ||
        (position->side_to_move != CHESS_WHITE &&
         position->side_to_move != CHESS_BLACK)) {
        return CHESS_STATUS_STALEMATE;
    }

    ChessMove legal_moves[CHESS_MAX_MOVES];
    const int legal_count = chess_generate_legal_moves(
        position, legal_moves, CHESS_MAX_MOVES);
    const bool check = chess_in_check(position, position->side_to_move);
    if (legal_count == 0) {
        return check ? CHESS_STATUS_CHECKMATE : CHESS_STATUS_STALEMATE;
    }
    if (position->halfmove_clock >= 100u) {
        return CHESS_STATUS_DRAW_FIFTY_MOVE;
    }
    if (chess_has_insufficient_material(position)) {
        return CHESS_STATUS_DRAW_MATERIAL;
    }
    return check ? CHESS_STATUS_CHECK : CHESS_STATUS_PLAYING;
}
