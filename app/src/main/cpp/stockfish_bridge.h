#ifndef KNIGHT_FORGE_STOCKFISH_BRIDGE_H
#define KNIGHT_FORGE_STOCKFISH_BRIDGE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

bool kf_stockfish_initialize(const char *engine_directory);
bool kf_stockfish_request_move(const char *fen, int elo, uint64_t request_id);
void kf_stockfish_shutdown(void);
void knightforge_on_stockfish_status(int ready, const char *message);
void knightforge_on_stockfish_move(uint64_t request_id, const char *uci_move);

#ifdef __cplusplus
}
#endif

#endif
