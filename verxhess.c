/*
 * VerXhess - a chess engine in C.
 * Copyright (C) 2026 redstoneilike44-code
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */
/*
 * VerXhess - a chess engine in C.
 * Part 1 + 2: the board (bitboards) and legal move generation, tested with perft.
 * Part 3-5: search (alpha-beta), evaluation, and the UCI protocol for chess GUIs.
 *
 * Bitboards: every piece type has one 64-bit number. Bit n is 1 if that piece
 * stands on square n. Square 0 is a8, square 7 is h8, square 56 is a1, 63 is h1
 * (we read the board from the top left, like a FEN string).
 *
 * Build:   gcc -O2 -o verxhess verxhess.c -lm -pthread
 * Run:     ./verxhess            (prints the start position)
 *          ./verxhess perft 5    (counts all move sequences 5 half-moves deep)
 *          ./verxhess test       (checks the move generator against known numbers)
 *          ./verxhess hashtest   (checks that the position fingerprints are updated correctly)
 *          ./verxhess            with no arguments: talks UCI (this is what Cute Chess uses)
 */
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/time.h>
#include <pthread.h>

/* Search features that were tested and proved stronger are switched on here. */
#ifndef USE_SEE
#define USE_SEE 1
#endif

/* Every search thread has its own copy of the board and search tables. */
#define TLS _Thread_local

typedef uint64_t U64;

enum { white, black, both };
enum { P, N, B, R, Q, K, p, n, b, r, q, k };          /* white pieces 0-5, black pieces 6-11 */
enum { wk = 1, wq = 2, bk = 4, bq = 8 };              /* castling rights, one bit each */
#define NO_SQ 64

/* ---------- small bit helpers ---------- */
#define get_bit(bb, sq) ((bb) & (1ULL << (sq)))
#define set_bit(bb, sq) ((bb) |= (1ULL << (sq)))
#define pop_bit(bb, sq) ((bb) &= ~(1ULL << (sq)))
#define lsb(bb)         (__builtin_ctzll(bb))          /* index of the lowest 1-bit */
#define count_bits(bb)  (__builtin_popcountll(bb))

static const char piece_char[] = "PNBRQKpnbrqk";

/* ---------- the board ---------- */
typedef struct {
    U64 bitboards[12];      /* one per piece type */
    U64 occupancies[3];     /* all white pieces, all black pieces, everything */
    int side;               /* who moves: white or black */
    int enpassant;          /* square a pawn can capture en passant on, or NO_SQ */
    int castle;             /* castling rights as bits: wk | wq | bk | bq */
    int halfmove;           /* moves since the last capture or pawn move (50-move rule) */
    int fullmove;
    U64 hash;               /* fingerprint of the position (Zobrist hashing), for the memory table */
} Board;

TLS Board pos;

/* ---------- attack tables, built once at start ---------- */
U64 pawn_attacks[2][64];
U64 knight_attacks[64];
U64 king_attacks[64];

static int on_board(int row, int col) { return row >= 0 && row < 8 && col >= 0 && col < 8; }

void init_attacks(void) {
    static const int knight_d[8][2] = {{-2,-1},{-2,1},{-1,-2},{-1,2},{1,-2},{1,2},{2,-1},{2,1}};
    static const int king_d[8][2]   = {{-1,-1},{-1,0},{-1,1},{0,-1},{0,1},{1,-1},{1,0},{1,1}};
    for (int sq = 0; sq < 64; sq++) {
        int row = sq / 8, col = sq % 8;        /* row 0 = rank 8 */
        pawn_attacks[white][sq] = pawn_attacks[black][sq] = 0;
        knight_attacks[sq] = king_attacks[sq] = 0;
        for (int dc = -1; dc <= 1; dc += 2) {
            if (on_board(row - 1, col + dc)) set_bit(pawn_attacks[white][sq], (row - 1) * 8 + col + dc);
            if (on_board(row + 1, col + dc)) set_bit(pawn_attacks[black][sq], (row + 1) * 8 + col + dc);
        }
        for (int i = 0; i < 8; i++) {
            if (on_board(row + knight_d[i][0], col + knight_d[i][1]))
                set_bit(knight_attacks[sq], (row + knight_d[i][0]) * 8 + col + knight_d[i][1]);
            if (on_board(row + king_d[i][0], col + king_d[i][1]))
                set_bit(king_attacks[sq], (row + king_d[i][0]) * 8 + col + king_d[i][1]);
        }
    }
}

/* Sliding pieces: walk in each direction until the edge or the first piece (which is included). */
static U64 slide(int sq, U64 occ, const int dirs[4][2]) {
    U64 att = 0;
    int row = sq / 8, col = sq % 8;
    for (int d = 0; d < 4; d++) {
        int rr = row + dirs[d][0], cc = col + dirs[d][1];
        while (on_board(rr, cc)) {
            int t = rr * 8 + cc;
            set_bit(att, t);
            if (get_bit(occ, t)) break;
            rr += dirs[d][0]; cc += dirs[d][1];
        }
    }
    return att;
}
static const int diag_dirs[4][2] = {{-1,-1},{-1,1},{1,-1},{1,1}};
static const int line_dirs[4][2] = {{-1,0},{1,0},{0,-1},{0,1}};

/* ---------- Magic bitboards: sliding attacks with one table lookup ----------
   Only the pieces on a slider's lines (its "mask", edges left out) can block it.
   Multiplying those blockers by a special "magic" number and keeping the top bits
   gives a unique index for every blocker arrangement, so the answer can be
   precomputed once at startup and simply looked up during the search. */
U64 bishop_mask[64], rook_mask[64];
U64 bishop_magic[64], rook_magic[64];
int bishop_shift[64], rook_shift[64];
U64 bishop_table[64][512];      /* at most 2^9 blocker patterns for a bishop */
U64 rook_table[64][4096];       /* at most 2^12 for a rook */

static U64 ray_mask(int sq, const int dirs[4][2]) {   /* the lines, without the edge squares */
    U64 m = 0;
    int row = sq / 8, col = sq % 8;
    for (int d = 0; d < 4; d++) {
        int rr = row + dirs[d][0], cc = col + dirs[d][1];
        while (on_board(rr + dirs[d][0], cc + dirs[d][1])) {
            set_bit(m, rr * 8 + cc);
            rr += dirs[d][0]; cc += dirs[d][1];
        }
    }
    return m;
}

static U64 magic_state = 0x9E3779B97F4A7C15ULL;
static U64 magic_rand(void) {
    magic_state ^= magic_state << 13; magic_state ^= magic_state >> 7; magic_state ^= magic_state << 17;
    return magic_state;
}

/* Try random numbers (with few 1-bits, those work best) until one maps every
   blocker pattern to a slot without two different answers colliding. */
static U64 find_magic(int sq, U64 mask, const int dirs[4][2], U64 *table, int *shift_out) {
    int bits = count_bits(mask), size = 1 << bits;
    static U64 occs[4096], atts[4096], used[4096];
    int n = 0;
    U64 occ = 0;
    do {   /* walk through every subset of the mask */
        occs[n] = occ; atts[n] = slide(sq, occ, dirs); n++;
        occ = (occ - mask) & mask;
    } while (occ);
    for (;;) {
        U64 magic = magic_rand() & magic_rand() & magic_rand();
        if (count_bits((mask * magic) & 0xFF00000000000000ULL) < 6) continue;
        memset(used, 0, sizeof(U64) * size);
        int ok = 1;
        for (int i = 0; i < n && ok; i++) {
            int idx = (int)((occs[i] * magic) >> (64 - bits));
            if (!used[idx]) used[idx] = atts[i];
            else if (used[idx] != atts[i]) ok = 0;    /* collision with a different answer */
        }
        if (ok) {
            for (int i = 0; i < size; i++) table[i] = used[i];
            *shift_out = 64 - bits;
            return magic;
        }
    }
}

void init_magics(void) {
    for (int sq = 0; sq < 64; sq++) {
        bishop_mask[sq] = ray_mask(sq, diag_dirs);
        rook_mask[sq]   = ray_mask(sq, line_dirs);
        bishop_magic[sq] = find_magic(sq, bishop_mask[sq], diag_dirs, bishop_table[sq], &bishop_shift[sq]);
        rook_magic[sq]   = find_magic(sq, rook_mask[sq],   line_dirs, rook_table[sq],   &rook_shift[sq]);
    }
}

static inline U64 bishop_attacks(int sq, U64 occ) {
    return bishop_table[sq][((occ & bishop_mask[sq]) * bishop_magic[sq]) >> bishop_shift[sq]];
}
static inline U64 rook_attacks(int sq, U64 occ) {
    return rook_table[sq][((occ & rook_mask[sq]) * rook_magic[sq]) >> rook_shift[sq]];
}
static inline U64 queen_attacks(int sq, U64 occ)  { return bishop_attacks(sq, occ) | rook_attacks(sq, occ); }

/* Test: the magic lookup must give exactly the same answer as walking the squares. */
int magic_test(void) {
    long long wrong = 0;
    for (int t = 0; t < 2000000; t++) {
        int sq = magic_rand() & 63;
        U64 occ = magic_rand() & magic_rand();
        if (bishop_attacks(sq, occ) != slide(sq, occ, diag_dirs)) wrong++;
        if (rook_attacks(sq, occ)   != slide(sq, occ, line_dirs)) wrong++;
    }
    printf("%s (%lld wrong out of 4000000)\n", wrong ? "MAGIC TEST FAILED" : "MAGIC TEST PASSED", wrong);
    return wrong ? 1 : 0;
}

/* ---------- Zobrist hashing: a random 64-bit number per (piece, square) ----------
   The fingerprint of a position = XOR of the numbers of everything on the board.
   XOR is its own undo, so a move only needs a few XORs to update it. */
U64 piece_keys[12][64], ep_keys[64], castle_keys[16], side_key;

static U64 rand_state = 1070372ULL;
static U64 random_u64(void) {           /* xorshift: a simple, fast pseudo-random generator */
    rand_state ^= rand_state << 13;
    rand_state ^= rand_state >> 7;
    rand_state ^= rand_state << 17;
    return rand_state;
}

void init_zobrist(void) {
    for (int pc = 0; pc < 12; pc++) for (int sq = 0; sq < 64; sq++) piece_keys[pc][sq] = random_u64();
    for (int sq = 0; sq < 64; sq++) ep_keys[sq] = random_u64();
    for (int c = 0; c < 16; c++) castle_keys[c] = random_u64();
    side_key = random_u64();
}

U64 compute_hash(void) {
    U64 h = 0;
    for (int pc = 0; pc < 12; pc++) {
        U64 bb = pos.bitboards[pc];
        while (bb) { int sq = lsb(bb); bb &= bb - 1; h ^= piece_keys[pc][sq]; }
    }
    if (pos.enpassant != NO_SQ) h ^= ep_keys[pos.enpassant];
    h ^= castle_keys[pos.castle];
    if (pos.side == black) h ^= side_key;
    return h;
}

/* Is square 'sq' attacked by 'by_side'? */
int is_attacked(int sq, int by_side) {
    U64 occ = pos.occupancies[both];
    int o = by_side * 6;                    /* offset to that side's pieces */
    if (pawn_attacks[by_side ^ 1][sq] & pos.bitboards[P + o]) return 1;
    if (knight_attacks[sq] & pos.bitboards[N + o]) return 1;
    if (king_attacks[sq] & pos.bitboards[K + o]) return 1;
    if (bishop_attacks(sq, occ) & (pos.bitboards[B + o] | pos.bitboards[Q + o])) return 1;
    if (rook_attacks(sq, occ) & (pos.bitboards[R + o] | pos.bitboards[Q + o])) return 1;
    return 0;
}

/* ---------- moves: packed into one int ---------- */
#define encode_move(src, tgt, pc, promo, cap, dbl, ep, cas) \
    ((src) | ((tgt) << 6) | ((pc) << 12) | ((promo) << 16) | ((cap) << 20) | ((dbl) << 21) | ((ep) << 22) | ((cas) << 23))
#define m_src(m)    ((m) & 0x3f)
#define m_tgt(m)    (((m) >> 6) & 0x3f)
#define m_piece(m)  (((m) >> 12) & 0xf)
#define m_promo(m)  (((m) >> 16) & 0xf)     /* 0 = no promotion (a pawn can never be the promoted piece) */
#define m_cap(m)    (((m) >> 20) & 1)
#define m_double(m) (((m) >> 21) & 1)
#define m_ep(m)     (((m) >> 22) & 1)
#define m_castle(m) (((m) >> 23) & 1)

typedef struct { int moves[256]; int count; } MoveList;
static inline void add_move(MoveList *l, int m) { l->moves[l->count++] = m; }

void move_to_uci(int m, char *out) {
    int s = m_src(m), t = m_tgt(m);
    out[0] = 'a' + s % 8; out[1] = '8' - s / 8;
    out[2] = 'a' + t % 8; out[3] = '8' - t / 8;
    out[4] = 0;
    if (m_promo(m)) { out[4] = "pnbrqkpnbrqk"[m_promo(m)]; out[5] = 0; }
}

/* Generate all pseudo-legal moves (make_move later throws out the ones that leave the king in check). */
void generate_moves(MoveList *list) {
    list->count = 0;
    int side = pos.side, o = side * 6;
    U64 own = pos.occupancies[side], opp = pos.occupancies[side ^ 1], occ = pos.occupancies[both];

    /* pawns */
    U64 bb = pos.bitboards[P + o];
    while (bb) {
        int src = lsb(bb); bb &= bb - 1;
        int fwd = side == white ? -8 : 8;
        int promo_row = side == white ? 1 : 6;   /* row 1 = rank 7, row 6 = rank 2 */
        int start_row = side == white ? 6 : 1;
        int tgt = src + fwd;
        if (!get_bit(occ, tgt)) {
            if (src / 8 == promo_row) {
                add_move(list, encode_move(src, tgt, P + o, Q + o, 0, 0, 0, 0));
                add_move(list, encode_move(src, tgt, P + o, R + o, 0, 0, 0, 0));
                add_move(list, encode_move(src, tgt, P + o, B + o, 0, 0, 0, 0));
                add_move(list, encode_move(src, tgt, P + o, N + o, 0, 0, 0, 0));
            } else {
                add_move(list, encode_move(src, tgt, P + o, 0, 0, 0, 0, 0));
                if (src / 8 == start_row && !get_bit(occ, tgt + fwd))
                    add_move(list, encode_move(src, tgt + fwd, P + o, 0, 0, 1, 0, 0));
            }
        }
        U64 att = pawn_attacks[side][src] & opp;
        while (att) {
            int t = lsb(att); att &= att - 1;
            if (src / 8 == promo_row) {
                add_move(list, encode_move(src, t, P + o, Q + o, 1, 0, 0, 0));
                add_move(list, encode_move(src, t, P + o, R + o, 1, 0, 0, 0));
                add_move(list, encode_move(src, t, P + o, B + o, 1, 0, 0, 0));
                add_move(list, encode_move(src, t, P + o, N + o, 1, 0, 0, 0));
            } else {
                add_move(list, encode_move(src, t, P + o, 0, 1, 0, 0, 0));
            }
        }
        if (pos.enpassant != NO_SQ && (pawn_attacks[side][src] & (1ULL << pos.enpassant)))
            add_move(list, encode_move(src, pos.enpassant, P + o, 0, 1, 0, 1, 0));
    }

    /* castling: squares between must be empty, king may not start in or pass through check */
    if (side == white) {
        if ((pos.castle & wk) && !get_bit(occ, 61) && !get_bit(occ, 62) &&
            !is_attacked(60, black) && !is_attacked(61, black))
            add_move(list, encode_move(60, 62, K, 0, 0, 0, 0, 1));
        if ((pos.castle & wq) && !get_bit(occ, 59) && !get_bit(occ, 58) && !get_bit(occ, 57) &&
            !is_attacked(60, black) && !is_attacked(59, black))
            add_move(list, encode_move(60, 58, K, 0, 0, 0, 0, 1));
    } else {
        if ((pos.castle & bk) && !get_bit(occ, 5) && !get_bit(occ, 6) &&
            !is_attacked(4, white) && !is_attacked(5, white))
            add_move(list, encode_move(4, 6, k, 0, 0, 0, 0, 1));
        if ((pos.castle & bq) && !get_bit(occ, 3) && !get_bit(occ, 2) && !get_bit(occ, 1) &&
            !is_attacked(4, white) && !is_attacked(3, white))
            add_move(list, encode_move(4, 2, k, 0, 0, 0, 0, 1));
    }

    /* knights, bishops, rooks, queens, king */
    for (int type = N; type <= K; type++) {
        int pc = type + o;
        U64 pieces = pos.bitboards[pc];
        while (pieces) {
            int src = lsb(pieces); pieces &= pieces - 1;
            U64 att;
            switch (type) {
                case N: att = knight_attacks[src]; break;
                case B: att = bishop_attacks(src, occ); break;
                case R: att = rook_attacks(src, occ); break;
                case Q: att = queen_attacks(src, occ); break;
                default: att = king_attacks[src]; break;
            }
            att &= ~own;
            while (att) {
                int t = lsb(att); att &= att - 1;
                add_move(list, encode_move(src, t, pc, 0, get_bit(opp, t) ? 1 : 0, 0, 0, 0));
            }
        }
    }
}

/* Which castling rights survive a move from/to each square (a rook or king moving or being captured). */
static const int castling_rights[64] = {
     7, 15, 15, 15,  3, 15, 15, 11,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    13, 15, 15, 15, 12, 15, 15, 14
};

/* Play a move on 'pos'. Returns 1 if legal, 0 if it leaves the own king in check (then pos is unchanged).
   The fingerprint (hash) is updated along the way with XOR. */
int make_move(int m) {
    Board backup = pos;
    int side = pos.side, o = side * 6;
    int src = m_src(m), tgt = m_tgt(m), pc = m_piece(m), promo = m_promo(m);

    pop_bit(pos.bitboards[pc], src);
    set_bit(pos.bitboards[pc], tgt);
    pos.hash ^= piece_keys[pc][src] ^ piece_keys[pc][tgt];
    pos.halfmove++;
    if (pc == P + o) pos.halfmove = 0;

    if (m_cap(m) && !m_ep(m)) {
        pos.halfmove = 0;
        int start = side == white ? p : P;
        for (int vp = start; vp < start + 6; vp++)
            if (get_bit(pos.bitboards[vp], tgt)) {
                pop_bit(pos.bitboards[vp], tgt);
                pos.hash ^= piece_keys[vp][tgt];
                break;
            }
    }
    if (promo) {
        pop_bit(pos.bitboards[pc], tgt);
        set_bit(pos.bitboards[promo], tgt);
        pos.hash ^= piece_keys[pc][tgt] ^ piece_keys[promo][tgt];
    }
    if (m_ep(m)) {
        pos.halfmove = 0;
        if (side == white) { pop_bit(pos.bitboards[p], tgt + 8); pos.hash ^= piece_keys[p][tgt + 8]; }
        else               { pop_bit(pos.bitboards[P], tgt - 8); pos.hash ^= piece_keys[P][tgt - 8]; }
    }
    if (pos.enpassant != NO_SQ) pos.hash ^= ep_keys[pos.enpassant];
    pos.enpassant = NO_SQ;
    if (m_double(m)) {
        pos.enpassant = side == white ? tgt + 8 : tgt - 8;
        pos.hash ^= ep_keys[pos.enpassant];
    }
    if (m_castle(m)) {
        int rook = side == white ? R : r, from = 0, to = 0;
        switch (tgt) {
            case 62: from = 63; to = 61; break;   /* white O-O   */
            case 58: from = 56; to = 59; break;   /* white O-O-O */
            case 6:  from = 7;  to = 5;  break;   /* black O-O   */
            case 2:  from = 0;  to = 3;  break;   /* black O-O-O */
        }
        pop_bit(pos.bitboards[rook], from);
        set_bit(pos.bitboards[rook], to);
        pos.hash ^= piece_keys[rook][from] ^ piece_keys[rook][to];
    }
    pos.hash ^= castle_keys[pos.castle];
    pos.castle &= castling_rights[src] & castling_rights[tgt];
    pos.hash ^= castle_keys[pos.castle];

    pos.occupancies[white] = pos.occupancies[black] = 0;
    for (int i = P; i <= K; i++) pos.occupancies[white] |= pos.bitboards[i];
    for (int i = p; i <= k; i++) pos.occupancies[black] |= pos.bitboards[i];
    pos.occupancies[both] = pos.occupancies[white] | pos.occupancies[black];

    pos.side ^= 1;
    pos.hash ^= side_key;
    if (pos.side == white) pos.fullmove++;

    if (is_attacked(lsb(pos.bitboards[K + o]), pos.side)) {   /* own king left in check: illegal */
        pos = backup;
        return 0;
    }
    return 1;
}

/* ---------- reading and printing positions ---------- */
#define START_FEN "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"

void parse_fen(const char *fen) {
    memset(&pos, 0, sizeof(pos));
    pos.enpassant = NO_SQ;
    int sq = 0;
    while (*fen && *fen != ' ') {
        char c = *fen++;
        if (c == '/') continue;
        if (c >= '1' && c <= '8') { sq += c - '0'; continue; }
        const char *at = strchr(piece_char, c);
        if (at) { set_bit(pos.bitboards[at - piece_char], sq); sq++; }
    }
    if (*fen) fen++;
    pos.side = (*fen == 'b') ? black : white;
    while (*fen && *fen != ' ') fen++;
    if (*fen) fen++;
    while (*fen && *fen != ' ') {
        switch (*fen) { case 'K': pos.castle |= wk; break; case 'Q': pos.castle |= wq; break;
                        case 'k': pos.castle |= bk; break; case 'q': pos.castle |= bq; break; }
        fen++;
    }
    if (*fen) fen++;
    if (*fen && *fen != '-') {
        int col = fen[0] - 'a', rank = fen[1] - '0';
        pos.enpassant = (8 - rank) * 8 + col;
    }
    while (*fen && *fen != ' ') fen++;
    pos.halfmove = 0; pos.fullmove = 1;
    if (*fen) sscanf(fen, " %d %d", &pos.halfmove, &pos.fullmove);
    for (int i = P; i <= K; i++) pos.occupancies[white] |= pos.bitboards[i];
    for (int i = p; i <= k; i++) pos.occupancies[black] |= pos.bitboards[i];
    pos.occupancies[both] = pos.occupancies[white] | pos.occupancies[black];
    pos.hash = compute_hash();
}

void print_board(void) {
    printf("\n");
    for (int row = 0; row < 8; row++) {
        printf("  %d ", 8 - row);
        for (int col = 0; col < 8; col++) {
            int sq = row * 8 + col; char c = '.';
            for (int i = 0; i < 12; i++) if (get_bit(pos.bitboards[i], sq)) c = piece_char[i];
            printf(" %c", c);
        }
        printf("\n");
    }
    printf("\n     a b c d e f g h\n\n");
    printf("  side to move: %s   castling: %c%c%c%c   en passant: %s\n\n",
           pos.side == white ? "white" : "black",
           pos.castle & wk ? 'K' : '-', pos.castle & wq ? 'Q' : '-',
           pos.castle & bk ? 'k' : '-', pos.castle & bq ? 'q' : '-',
           pos.enpassant == NO_SQ ? "-" : (char[]){ 'a' + pos.enpassant % 8, '8' - pos.enpassant / 8, 0 });
}

/* ---------- perft: count every legal move sequence to a depth ---------- */
long long perft(int depth) {
    MoveList list;
    generate_moves(&list);
    long long nodes = 0;
    for (int i = 0; i < list.count; i++) {
        Board backup = pos;
        if (!make_move(list.moves[i])) continue;
        nodes += depth == 1 ? 1 : perft(depth - 1);
        pos = backup;
    }
    return nodes;
}

static double now_seconds(void) {
    struct timeval tv; gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

/* Known correct perft results for tricky positions (from the chess programming community). */
int run_tests(void) {
    struct { const char *name, *fen; int depth; long long expected; } tests[] = {
        {"start position", START_FEN, 5, 4865609},
        {"kiwipete (castling, pins)", "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", 4, 4085603},
        {"position 3 (en passant, checks)", "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1", 5, 674624},
        {"position 4 (promotions)", "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1", 4, 422333},
        {"position 5", "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8", 4, 2103487},
        {"position 6", "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10", 4, 3894594},
    };
    int ok = 1;
    long long total = 0;
    double t0 = now_seconds();
    for (unsigned i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        parse_fen(tests[i].fen);
        long long got = perft(tests[i].depth);
        total += got;
        int pass = got == tests[i].expected;
        ok &= pass;
        printf("%-34s depth %d: %10lld  (expected %10lld)  %s\n",
               tests[i].name, tests[i].depth, got, tests[i].expected, pass ? "OK" : "WRONG");
    }
    double t = now_seconds() - t0;
    printf("\n%s  %lld positions in %.2f s = %.0f positions per second\n",
           ok ? "ALL TESTS PASSED." : "SOME TESTS FAILED.", total, t, total / t);
    return ok ? 0 : 1;
}

/* Walk the move tree and check at every node that the step-by-step hash equals a fresh one. */
long long hash_errors = 0;
void hash_walk(int depth) {
    if (pos.hash != compute_hash()) hash_errors++;
    if (depth == 0) return;
    MoveList list; generate_moves(&list);
    for (int i = 0; i < list.count; i++) {
        Board backup = pos;
        if (!make_move(list.moves[i])) continue;
        hash_walk(depth - 1);
        pos = backup;
    }
}

/* =====================================================================
   Part 4: EVALUATION - how good is a position? (in centipawns: 100 = one pawn)
   ===================================================================== */
static const int piece_value[6] = { 100, 320, 330, 500, 900, 0 };   /* simple values, used to sort captures */

/* ---------- All evaluation numbers live in params.h ----------
   Every number is a {middlegame, endgame} pair. The final score blends the two by how much
   material is left ("tapered evaluation"). The starting values came from PeSTO (by Ronald
   Friederich) plus my first guesses; the Texel tuner (./verxhess tune) improves them from games. */
typedef struct { int mg, eg; } S;
#include "params.h"
static const int phase_inc[6] = { 0, 1, 1, 2, 4, 0 };   /* how much each piece counts as "middlegame" */

U64 passed_mask[2][64];     /* squares that must be free of enemy pawns for a pawn to be "passed" */
U64 file_mask[8], adjacent_mask[8];

void init_eval(void) {
    for (int f = 0; f < 8; f++) {
        file_mask[f] = 0;
        for (int r = 0; r < 8; r++) set_bit(file_mask[f], r * 8 + f);
    }
    for (int f = 0; f < 8; f++)
        adjacent_mask[f] = (f > 0 ? file_mask[f - 1] : 0) | (f < 7 ? file_mask[f + 1] : 0);
    for (int sq = 0; sq < 64; sq++) {
        int row = sq / 8, col = sq % 8;
        passed_mask[white][sq] = passed_mask[black][sq] = 0;
        for (int c = col - 1; c <= col + 1; c++) {
            if (c < 0 || c > 7) continue;
            for (int rr = 0; rr < row; rr++) set_bit(passed_mask[white][sq], rr * 8 + c);
            for (int rr = row + 1; rr < 8; rr++) set_bit(passed_mask[black][sq], rr * 8 + c);
        }
    }
}

static int center_distance(int sq) {    /* 0 in the middle, 6 in a corner */
    int row = sq / 8, col = sq % 8;
    int dr = row < 4 ? 3 - row : row - 4, dc = col < 4 ? 3 - col : col - 4;
    return dr + dc;
}

/* Mop-up: when one side is far ahead in the endgame, push the enemy king to the edge
   and bring the own king close. This lets it actually finish won endgames like K+Q vs K. */
static int mop_up(int winner_king, int loser_king) {
    int dist = abs(winner_king / 8 - loser_king / 8) + abs(winner_king % 8 - loser_king % 8);
    return 10 * center_distance(loser_king) + 4 * (14 - dist);
}

/* Tracing, for the tuner: instead of only adding numbers up, also count how often each
   number was used (white counts +1, black counts -1). Off during normal play. */
int trace_on = 0;
int trace_count[NPARAMS];
int trace_phase, trace_mop;

#define ADD(side, idx, cnt) do { \
        mg[side] += EP[idx].mg * (cnt); eg[side] += EP[idx].eg * (cnt); \
        if (trace_on) trace_count[idx] += (side) == white ? (cnt) : -(cnt); \
    } while (0)

int evaluate(void) {
    int mg[2] = { 0, 0 }, eg[2] = { 0, 0 }, material[2] = { 0, 0 }, phase = 0;
    U64 occ = pos.occupancies[both];
    int king_sq[2] = { lsb(pos.bitboards[K]), lsb(pos.bitboards[k]) };
    if (trace_on) memset(trace_count, 0, sizeof(trace_count));

    /* squares each side's pawns attack: pieces avoid those, so they don't count as mobility */
    U64 pawn_att[2] = { 0, 0 };
    for (int side = white; side <= black; side++) {
        U64 bb = pos.bitboards[P + side * 6];
        while (bb) { int sq = lsb(bb); bb &= bb - 1; pawn_att[side] |= pawn_attacks[side][sq]; }
    }
    /* the "king zone": the king's square and the squares around it */
    U64 king_zone[2] = { king_attacks[king_sq[white]] | (1ULL << king_sq[white]),
                         king_attacks[king_sq[black]] | (1ULL << king_sq[black]) };
    int attack_weight[2] = { 0, 0 }, attackers[2] = { 0, 0 };   /* attacks BY this side on the enemy king */

    for (int side = white; side <= black; side++) {
        int o = side * 6, enemy = side ^ 1;
        U64 own_pawns = pos.bitboards[P + o], enemy_pawns = pos.bitboards[P + enemy * 6];
        U64 mobility_area = ~pos.occupancies[side] & ~pawn_att[enemy];

        for (int type = P; type <= K; type++) {
            U64 bb = pos.bitboards[type + o];
            while (bb) {
                int sq = lsb(bb); bb &= bb - 1;
                int tsq = side == white ? sq : (sq ^ 56);    /* mirror the board for black */
                int file = sq % 8;
                if (type != K) ADD(side, PIECE_VALUE + type, 1);
                ADD(side, PST + type * 64 + tsq, 1);
                phase += phase_inc[type];
                material[side] += piece_value[type];

                U64 att = 0; int weight = 0;
                switch (type) {
                case P:
                    if (!(passed_mask[side][sq] & enemy_pawns))                       /* passed pawn */
                        ADD(side, PASSED + (side == white ? 6 - sq / 8 : sq / 8 - 1), 1);
                    if (!(adjacent_mask[file] & own_pawns)) ADD(side, ISOLATED, 1);
                    if (count_bits(file_mask[file] & own_pawns) > 1) ADD(side, DOUBLED, 1);
                    break;
                case N:   /* mobility: how many useful squares can this piece reach? */
                    att = knight_attacks[sq]; ADD(side, MOB_N + count_bits(att & mobility_area), 1); weight = 2; break;
                case B:
                    att = bishop_attacks(sq, occ); ADD(side, MOB_B + count_bits(att & mobility_area), 1); weight = 2; break;
                case R:
                    att = rook_attacks(sq, occ); ADD(side, MOB_R + count_bits(att & mobility_area), 1); weight = 3;
                    if (!(file_mask[file] & own_pawns))                               /* rook on an open file */
                        ADD(side, (file_mask[file] & enemy_pawns) ? ROOK_SEMI : ROOK_OPEN, 1);
                    break;
                case Q:
                    att = queen_attacks(sq, occ); ADD(side, MOB_Q + count_bits(att & mobility_area), 1); weight = 5; break;
                default: break;
                }
                if (weight && (att & king_zone[enemy])) {      /* this piece eyes the enemy king */
                    attackers[side]++;
                    attack_weight[side] += weight * count_bits(att & king_zone[enemy]);
                }
            }
        }
        if (count_bits(pos.bitboards[B + o]) >= 2) ADD(side, BISHOP_PAIR, 1);

        /* Pawn shield: pawns right in front of the king protect it; open files next to it are dangerous */
        int ks = king_sq[side], kf = ks % 8, kr = ks / 8, ahead = side == white ? -1 : 1;
        for (int f = kf - 1; f <= kf + 1; f++) {
            if (f < 0 || f > 7) continue;
            if (!(file_mask[f] & own_pawns)) {
                ADD(side, KFILE_NOPAWN, 1);
                if (!(file_mask[f] & enemy_pawns)) ADD(side, KFILE_OPEN, 1);
                continue;
            }
            int r1 = kr + ahead, r2 = kr + 2 * ahead;
            if (r1 >= 0 && r1 < 8 && get_bit(own_pawns, r1 * 8 + f)) ADD(side, SHIELD1, 1);
            else if (r2 >= 0 && r2 < 8 && get_bit(own_pawns, r2 * 8 + f)) ADD(side, SHIELD2, 1);
        }
    }

    /* King safety: the more (and stronger) enemy pieces aim at the squares around a king,
       the worse. The danger grows faster than the attack itself (w and w*w), so two attackers
       together count much more than two separate ones. The tuner learns both numbers. */
    for (int side = white; side <= black; side++) {
        int enemy = side ^ 1;
        if (attackers[enemy] >= 2) {
            int w = attack_weight[enemy] > 30 ? 30 : attack_weight[enemy];
            ADD(side, KING_DANGER, w);
            ADD(side, KING_DANGER + 1, w * w / 8);
        }
    }

    ADD(pos.side, TEMPO, 1);      /* tempo: having the move is worth a little */

    if (phase > 24) phase = 24;
    int mg_score = mg[white] - mg[black], eg_score = eg[white] - eg[black];
    int score = (mg_score * phase + eg_score * (24 - phase)) / 24;

    int mop = 0;
    if (phase <= 6) {
        int diff = material[white] - material[black];
        if (diff >= 300)  mop += mop_up(king_sq[white], king_sq[black]);
        if (diff <= -300) mop -= mop_up(king_sq[black], king_sq[white]);
    }
    score += mop;
    if (trace_on) { trace_phase = phase; trace_mop = mop; }
    return pos.side == white ? score : -score;
}

/* Test: the evaluation must be fair. A position and its mirror image (colors swapped,
   board flipped) must get exactly the same score for the side to move. */
int eval_symmetry_test(void) {
    const char *fens[] = { START_FEN,
        "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1",
        "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1",
        "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1",
        "r1bq1rk1/ppp2ppp/2np1n2/2b1p3/2B1P3/2NP1N2/PPP2PPP/R1BQ1RK1 w - - 0 1",
        "6k1/5ppp/8/8/8/8/1Q6/6K1 b - - 0 1",
        "2kr3r/ppp2ppp/2n5/3q4/3P4/2P2N2/P4PPP/R2Q1RK1 b - - 0 1" };
    int bad = 0;
    for (int i = 0; i < 7; i++) {
        parse_fen(fens[i]);
        int e1 = evaluate();
        Board b = pos, m; memset(&m, 0, sizeof(m));
        for (int pc = 0; pc < 12; pc++) {
            U64 bb = b.bitboards[pc];
            while (bb) { int sq = lsb(bb); bb &= bb - 1; set_bit(m.bitboards[(pc + 6) % 12], sq ^ 56); }
        }
        for (int pc = 0; pc < 6; pc++) { m.occupancies[white] |= m.bitboards[pc]; m.occupancies[black] |= m.bitboards[pc + 6]; }
        m.occupancies[both] = m.occupancies[white] | m.occupancies[black];
        m.side = b.side ^ 1;
        m.enpassant = b.enpassant == NO_SQ ? NO_SQ : (b.enpassant ^ 56);
        m.castle = ((b.castle & 3) << 2) | ((b.castle >> 2) & 3);
        pos = m; pos.hash = compute_hash();
        int e2 = evaluate();
        printf("position %d: %5d  mirrored: %5d  %s\n", i + 1, e1, e2, e1 == e2 ? "OK" : "WRONG");
        if (e1 != e2) bad++;
    }
    printf("%s\n", bad ? "EVAL TEST FAILED" : "EVAL TEST PASSED");
    return bad;
}

/* =====================================================================
   Part 3: SEARCH - alpha-beta with a memory table, move ordering and time control
   ===================================================================== */
#define INF 50000
#define MATE 49000
#define MATE_BOUND 48000
#define MAX_PLY 128

TLS int ply;
TLS long long nodes;
TLS int my_tid;                       /* 0 = main thread, 1.. = helper threads */
volatile int stopped;                 /* shared: any thread (or the clock) can stop them all */
int time_set;
int num_threads = 1;                  /* UCI option Threads */
#define MAX_THREADS 64
volatile long long shared_nodes[MAX_THREADS];   /* each helper reports its node count here */
double stop_time, soft_time, search_start;
TLS int killers[2][MAX_PLY];
TLS int history_score[12][64];
TLS int root_best, root_prev_best;
/* Optional search features, switched on at build time with -DUSE_<NAME> (so each can be tested alone):
   SEE LMP HMALUS IMPROVING NMEVAL NMR QTT COUNTER */
TLS int eval_stack[MAX_PLY];          /* static evaluation at each ply (for the 'improving' test) */
TLS int counter_move[12][64];         /* the reply that refuted the previous move last time */
TLS int cm_cur;                       /* counter move of the node being searched */
/* Late move reductions grow with depth and with how late the move comes:
   reduction = 0.75 + ln(depth) * ln(move number) / 2.25 (a formula many strong engines use) */
int lmr_table[64][64];
void init_lmr(void) {
    for (int d = 1; d < 64; d++)
        for (int m = 1; m < 64; m++)
            lmr_table[d][m] = (int)(0.75 + log(d) * log(m) / 2.25);
}   /* best root move: in this iteration, and in the previous one */

TLS U64 rep_table[2048];     /* fingerprints of earlier positions, to spot repetitions */
TLS int rep_count;

/* Memory table (transposition table): remembers results for positions already searched. */
enum { TT_EXACT, TT_UPPER, TT_LOWER };
/* The table is shared by all threads and has no locks. To stay safe when two threads write the
   same entry at once, each entry is two 64-bit words: the data, and the fingerprint XOR the data.
   If a torn write mixes two entries, the XOR check fails and the entry is simply ignored. */
typedef struct { U64 key_x, data; } TTEntry;
TTEntry *tt;
size_t tt_size;

void tt_init(int megabytes) {
    free(tt);
    tt_size = (size_t)megabytes * 1024 * 1024 / sizeof(TTEntry);
    tt = calloc(tt_size, sizeof(TTEntry));
}
void tt_clear(void) { memset(tt, 0, tt_size * sizeof(TTEntry)); }

/* Mate scores are stored relative to the position, not the root. */
static int score_to_tt(int s)   { return s > MATE_BOUND ? s + ply : s < -MATE_BOUND ? s - ply : s; }
static int score_from_tt(int s) { return s > MATE_BOUND ? s - ply : s < -MATE_BOUND ? s + ply : s; }

/* data layout: move 24 bits | score+65536 18 bits | depth 8 bits | flag 2 bits */
void tt_store(int depth, int score, int flag, int move) {
    TTEntry *e = &tt[pos.hash % tt_size];
#ifdef USE_QTT
    if (depth <= 0) {                    /* a quiescence result never replaces a real search result */
        U64 old = e->data;
        if (old && ((old >> 42) & 0xFF) >= 1) return;
    }
    if (depth < 0) depth = 0;
#endif
    if (depth > 255) depth = 255;
    U64 data = (U64)(move & 0xFFFFFF) | ((U64)(score_to_tt(score) + 65536) << 24)
             | ((U64)depth << 42) | ((U64)flag << 50);
    e->data = data;
    e->key_x = pos.hash ^ data;
}

int tt_probe(int depth, int alpha, int beta, int *score, int *move) {
    TTEntry *e = &tt[pos.hash % tt_size];
    U64 data = e->data, key_x = e->key_x;
    if ((key_x ^ data) != pos.hash) return 0;
    *move = (int)(data & 0xFFFFFF);
    int edepth = (int)((data >> 42) & 0xFF), flag = (int)((data >> 50) & 3);
    if (edepth < depth) return 0;
    int s = score_from_tt((int)((data >> 24) & 0x3FFFF) - 65536);
    if (flag == TT_EXACT) { *score = s; return 1; }
    if (flag == TT_UPPER && s <= alpha) { *score = s; return 1; }
    if (flag == TT_LOWER && s >= beta) { *score = s; return 1; }
    return 0;
}

static double now_ms(void) { return now_seconds() * 1000.0; }

static void check_time(void) {
    if (time_set && now_ms() > stop_time) stopped = 1;
    if (my_tid) shared_nodes[my_tid] = nodes;
}

static int is_repetition(void) {
    int limit = rep_count - pos.halfmove;
    if (limit < 0) limit = 0;
    for (int i = rep_count - 1; i >= limit; i--)
        if (rep_table[i] == pos.hash) return 1;
    return 0;
}

static int piece_on(int sq) {
    for (int i = 0; i < 12; i++) if (get_bit(pos.bitboards[i], sq)) return i;
    return -1;
}

#ifdef USE_SEE
static U64 attackers_to(int sq, U64 occ) {
    return (pawn_attacks[black][sq] & pos.bitboards[P]) | (pawn_attacks[white][sq] & pos.bitboards[p])
         | (knight_attacks[sq] & (pos.bitboards[N] | pos.bitboards[n]))
         | (king_attacks[sq] & (pos.bitboards[K] | pos.bitboards[k]))
         | (bishop_attacks(sq, occ) & (pos.bitboards[B] | pos.bitboards[Q] | pos.bitboards[b] | pos.bitboards[q]))
         | (rook_attacks(sq, occ) & (pos.bitboards[R] | pos.bitboards[Q] | pos.bitboards[r] | pos.bitboards[q]));
}

/* Static exchange evaluation: after all the captures and recaptures on the target square,
   does the side making move m come out at least 'threshold' ahead? (pins are ignored) */
int see_ge(int m, int threshold) {
    if (m_promo(m) || m_castle(m)) return 0 >= threshold;
    int from = m_src(m), to = m_tgt(m);
    int vp = m_ep(m) ? P : piece_on(to);
    int swap = (vp < 0 ? 0 : piece_value[vp % 6]) - threshold;
    if (swap < 0) return 0;
    swap = piece_value[m_piece(m) % 6] - swap;
    if (swap <= 0) return 1;
    U64 occ = pos.occupancies[both] ^ (1ULL << from) ^ (1ULL << to);
    if (m_ep(m)) occ ^= 1ULL << (pos.side == white ? to + 8 : to - 8);
    U64 bq = pos.bitboards[B] | pos.bitboards[Q] | pos.bitboards[b] | pos.bitboards[q];
    U64 rq = pos.bitboards[R] | pos.bitboards[Q] | pos.bitboards[r] | pos.bitboards[q];
    U64 attackers = attackers_to(to, occ) & occ;
    int stm = pos.side, res = 1;
    for (;;) {
        stm ^= 1;
        attackers &= occ;
        U64 mine = attackers & pos.occupancies[stm], bb;
        if (!mine) break;
        res ^= 1;
        int o = stm * 6;
        if ((bb = mine & pos.bitboards[P + o])) {
            if ((swap = piece_value[P] - swap) < res) break;
            occ ^= bb & -bb;
            attackers |= bishop_attacks(to, occ) & bq;
        } else if ((bb = mine & pos.bitboards[N + o])) {
            if ((swap = piece_value[N] - swap) < res) break;
            occ ^= bb & -bb;
        } else if ((bb = mine & pos.bitboards[B + o])) {
            if ((swap = piece_value[B] - swap) < res) break;
            occ ^= bb & -bb;
            attackers |= bishop_attacks(to, occ) & bq;
        } else if ((bb = mine & pos.bitboards[R + o])) {
            if ((swap = piece_value[R] - swap) < res) break;
            occ ^= bb & -bb;
            attackers |= rook_attacks(to, occ) & rq;
        } else if ((bb = mine & pos.bitboards[Q + o])) {
            if ((swap = piece_value[Q] - swap) < res) break;
            occ ^= bb & -bb;
            attackers |= (bishop_attacks(to, occ) & bq) | (rook_attacks(to, occ) & rq);
        } else
            return (attackers & ~pos.occupancies[stm]) ? res ^ 1 : res;   /* the king recaptures only if nothing guards the square */
    }
    return res;
}
#endif

/* Order moves: memory-table move first, then captures (big victim, small attacker first),
   promotions, "killer" moves that caused cutoffs before, then the rest by history. */
static int score_move(int m, int tt_move) {
    if (m == tt_move) return 2000000;
    if (m_cap(m)) {
        int victim = m_ep(m) ? P : piece_on(m_tgt(m)) % 6;
#ifdef USE_SEE
        if (!m_promo(m) && !see_ge(m, 0)) return 100000 + 10 * piece_value[victim] - m_piece(m) % 6;   /* losing capture: after quiet moves with good history */
#endif
        return 1000000 + 100 * piece_value[victim] / 10 - m_piece(m) % 6;
    }
    if (m_promo(m)) return 900000 + piece_value[m_promo(m) % 6];
    if (killers[0][ply] == m) return 800000;
    if (killers[1][ply] == m) return 700000;
#ifdef USE_COUNTER
    if (m == cm_cur) return 650000;
#endif
    return history_score[m_piece(m)][m_tgt(m)];
}

static void pick_best(MoveList *list, int *scores, int start) {
    int best = start;
    for (int i = start + 1; i < list->count; i++) if (scores[i] > scores[best]) best = i;
    int tm = list->moves[start]; list->moves[start] = list->moves[best]; list->moves[best] = tm;
    int ts = scores[start]; scores[start] = scores[best]; scores[best] = ts;
}

/* Quiescence search: keep looking at captures until the position is quiet. */
int quiescence(int alpha, int beta) {
    if ((nodes & 2047) == 0) check_time();
    nodes++;
#ifdef USE_QTT
    int q_old_alpha = alpha;
    if (beta - alpha == 1) { int tts, ttm; if (tt_probe(0, alpha, beta, &tts, &ttm)) return tts; }
#endif
    int stand = evaluate();
    if (ply >= MAX_PLY - 1) return stand;
    if (stand >= beta) return stand;
    if (stand > alpha) alpha = stand;
#ifdef USE_COUNTER
    cm_cur = 0;
#endif

    MoveList list; generate_moves(&list);
    int scores[256];
    for (int i = 0; i < list.count; i++) scores[i] = score_move(list.moves[i], 0);
    int best = stand;
    for (int i = 0; i < list.count; i++) {
        pick_best(&list, scores, i);
        int m = list.moves[i];
        if (!m_cap(m) && !m_promo(m)) continue;
#ifdef USE_SEE
        if (!m_promo(m) && !see_ge(m, 0)) continue;       /* a capture that loses material is not worth looking at */
#endif
        Board backup = pos;
        if (!make_move(m)) continue;
        ply++;
        int score = -quiescence(-beta, -alpha);
        ply--;
        pos = backup;
        if (stopped) return 0;
        if (score > best) best = score;
        if (score > alpha) alpha = score;
        if (score >= beta) {
#ifdef USE_QTT
            tt_store(0, score, TT_LOWER, 0);
#endif
            return score;
        }
    }
#ifdef USE_QTT
    tt_store(0, best, best > q_old_alpha ? TT_EXACT : TT_UPPER, 0);
#endif
    return best;
}

static int has_pieces(int side) {   /* anything besides pawns and king? (null move is unsafe without) */
    int o = side * 6;
    return (pos.bitboards[N + o] | pos.bitboards[B + o] | pos.bitboards[R + o] | pos.bitboards[Q + o]) != 0;
}

/* ---------------------------------------------------------------------
   Search tree recorder. It only WATCHES the search and never changes it.
   When the option ShowTree is on, the top plies of the tree the search really walked
   (each position with the score it got and how many nodes were spent below it) are
   written out after every finished depth, for the live tree map in tools/viewer.
   To keep the picture readable it keeps every first move, the first 8 replies to each,
   the first 4 answers to each of those, and the first 2 after that.
   --------------------------------------------------------------------- */
#define TREE_MAX 1400
#define TREE_PLY 4
typedef struct { int parent, kid, sib, move, score, bound, visits, ply, nkids; } TNode;
static TNode tree[TREE_MAX];
static int tree_n, tree_stack[TREE_PLY + 1];
static TLS int tree_on, tree_last_move;   /* only the main thread records the tree */

int negamax(int alpha, int beta, int depth);

/* Negamax alpha-beta: the score is always from the point of view of the side to move. */
int negamax_inner(int alpha, int beta, int depth) {
    int prev_move = ply ? tree_last_move : 0;          /* the move that led here (0 after a null move) */
    (void)prev_move;
    if ((nodes & 2047) == 0) check_time();
    if (ply && (pos.halfmove >= 100 || is_repetition())) return 0;
    if (ply >= MAX_PLY - 1) return evaluate();

    int pv_node = beta - alpha > 1;
    int tt_move = 0, tt_score;
    if (ply && tt_probe(depth, alpha, beta, &tt_score, &tt_move) && !pv_node) return tt_score;
    /* At the root, always search the previous iteration's best move first. Then, if time runs out
       in the middle of an iteration, the move we play is at least as good as last time. */
    if (ply == 0 && root_prev_best) tt_move = root_prev_best;

    int in_check = is_attacked(lsb(pos.bitboards[pos.side == white ? K : k]), pos.side ^ 1);
    if (in_check) depth++;                 /* check extension: never stop thinking while in check */
    if (depth <= 0) return quiescence(alpha, beta);
    nodes++;

    /* Static evaluation of this position, used by the pruning tricks below. */
    int static_eval = in_check ? -INF : evaluate();
    eval_stack[ply] = static_eval;
#ifdef USE_IMPROVING
    int improving = ply >= 2 && eval_stack[ply - 2] != -INF && static_eval > eval_stack[ply - 2];
#else
    int improving = 0;
#endif

    /* Null move: "if I pass and I'm still winning, this position is good enough". Saves lots of time. */
    if (!in_check && !pv_node && depth >= 3 && ply && has_pieces(pos.side)
#ifdef USE_NMEVAL
        && static_eval >= beta
#endif
        ) {
#ifdef USE_NMR
        int nm_depth = depth - 4 - depth / 6;           /* reduce more when far from the horizon */
#else
        int nm_depth = depth - 3;
#endif
        Board backup = pos;
        pos.side ^= 1; pos.hash ^= side_key;
        if (pos.enpassant != NO_SQ) { pos.hash ^= ep_keys[pos.enpassant]; pos.enpassant = NO_SQ; }
        rep_table[rep_count++] = backup.hash;
        ply++;
        int score = -(tree_last_move = 0, negamax(-beta, -beta + 1, nm_depth));
        ply--; rep_count--;
        pos = backup;
        if (stopped) return 0;
        if (score >= beta) return beta;
    }

    /* Reverse futility pruning: if we are already far above beta near the end of a line,
       the opponent will avoid this position anyway; no need to search it. */
    if (!pv_node && !in_check && depth <= 3 && beta < MATE_BOUND && beta > -MATE_BOUND
        && static_eval - 120 * (depth - improving) >= beta)
        return static_eval;

    /* Futility pruning margins: how much a quiet move could possibly gain at depth 1, 2, 3. */
    static const int futility_margin[4] = { 0, 200, 350, 500 };
    int can_futility = !pv_node && !in_check && depth <= 3 && alpha > -MATE_BOUND && alpha < MATE_BOUND
                       && static_eval + futility_margin[depth] <= alpha;

    MoveList list; generate_moves(&list);
    int scores[256];
#ifdef USE_COUNTER
    cm_cur = prev_move ? counter_move[m_piece(prev_move)][m_tgt(prev_move)] : 0;
#endif
    for (int i = 0; i < list.count; i++) scores[i] = score_move(list.moves[i], tt_move);

#ifdef USE_HMALUS
    int quiets[64], nq = 0;
#endif
    int legal = 0, best = -INF, best_move = 0, old_alpha = alpha;
    for (int i = 0; i < list.count; i++) {
        pick_best(&list, scores, i);
        int m = list.moves[i];
        Board backup = pos;
        rep_table[rep_count++] = pos.hash;
        if (!make_move(m)) { rep_count--; continue; }
        legal++;
        int quiet = !m_cap(m) && !m_promo(m);
        int gives_check = is_attacked(lsb(pos.bitboards[pos.side == white ? K : k]), pos.side ^ 1);

        /* Futility pruning: a quiet move cannot lift a hopeless position near the leaves. */
        if (can_futility && quiet && !gives_check && legal > 1) {
            pos = backup; rep_count--;
            continue;
        }

#ifdef USE_LMP
        /* Late move pruning: deep in the move list, near the leaves, quiet moves are very unlikely to matter. */
        if (!pv_node && !in_check && quiet && !gives_check && depth <= 4 && best > -MATE_BOUND
            && legal > (3 + depth * depth) / (2 - improving)) {
            pos = backup; rep_count--;
            continue;
        }
#endif

        ply++;
        int score;
        if (legal == 1) score = -(tree_last_move = m, negamax(-beta, -alpha, depth - 1));
        else {
            /* Late move reductions: moves sorted late are rarely best, so search them less deep first.
               If one surprises us, it gets a full-depth search after all. */
            int reduction = 0;
            if (depth >= 3 && legal > 3 && quiet && !in_check && !gives_check
                && m != killers[0][ply - 1] && m != killers[1][ply - 1]) {
                reduction = lmr_table[depth < 64 ? depth : 63][legal < 64 ? legal : 63];
                if (pv_node && reduction > 0) reduction--;      /* be more careful on the main line */
#ifdef USE_IMPROVING
                if (improving && reduction > 1) reduction--;
#endif
                if (reduction > depth - 2) reduction = depth - 2;
                if (reduction < 1) reduction = 1;
            }
            score = -(tree_last_move = m, negamax(-alpha - 1, -alpha, depth - 1 - reduction));      /* cheap, maybe reduced */
            if (reduction && score > alpha)
                score = -(tree_last_move = m, negamax(-alpha - 1, -alpha, depth - 1));              /* surprise: full depth */
            if (score > alpha && score < beta)
                score = -(tree_last_move = m, negamax(-beta, -alpha, depth - 1));                   /* really better: full window */
        }
        ply--; rep_count--;
        pos = backup;
        if (stopped) return 0;
#ifdef USE_HMALUS
        if (quiet && nq < 64) quiets[nq++] = m;
#endif

        if (score > best) {
            best = score; best_move = m;
            if (score > alpha) {
                alpha = score;
                if (ply == 0) root_best = m;
                if (alpha >= beta) {
                    if (!m_cap(m)) {
                        killers[1][ply] = killers[0][ply];
                        killers[0][ply] = m;
                        history_score[m_piece(m)][m_tgt(m)] += depth * depth;
#ifdef USE_HMALUS
                        if (quiet) for (int j = 0; j < nq - 1; j++) {      /* the quiet moves tried before it failed */
                            int *h = &history_score[m_piece(quiets[j])][m_tgt(quiets[j])];
                            *h -= depth * depth;
                            if (*h < -600000) *h = -600000;
                        }
#endif
#ifdef USE_COUNTER
                        if (prev_move) counter_move[m_piece(prev_move)][m_tgt(prev_move)] = m;
#endif
                        if (history_score[m_piece(m)][m_tgt(m)] > 600000) {   /* keep below killers and captures */
                            for (int a = 0; a < 12; a++) for (int c = 0; c < 64; c++) history_score[a][c] /= 2;
                        }
                    }
                    tt_store(depth, best, TT_LOWER, best_move);
                    return best;
                }
            }
        }
    }
    if (legal == 0) return in_check ? -MATE + ply : 0;   /* checkmate or stalemate */
    tt_store(depth, best, alpha > old_alpha ? TT_EXACT : TT_UPPER, best_move);
    return best;
}

int negamax(int alpha, int beta, int depth) {
    if (!tree_on || ply > TREE_PLY) return negamax_inner(alpha, beta, depth);
    int mv = tree_last_move, idx = -1;
    if (ply == 0) {                          /* a new root search: start a fresh tree */
        tree_n = 1;
        tree[0] = (TNode){ -1, -1, -1, 0, 0, 0, 0, 0, 0 };
        idx = 0;
    } else {
        int par = tree_stack[ply - 1];
        if (par >= 0 && mv) {                /* (null-move searches have no move and are left out) */
            for (int k = tree[par].kid; k >= 0; k = tree[k].sib)
                if (tree[k].move == mv) { idx = k; break; }   /* same move searched again (re-search) */
            int cap = ply == 1 ? 1000 : ply == 2 ? 8 : ply == 3 ? 4 : 2;
            if (idx < 0 && tree[par].nkids < cap && tree_n < TREE_MAX) {
                idx = tree_n++;
                tree[idx] = (TNode){ par, -1, tree[par].kid, mv, 0, 0, 0, ply, 0 };
                tree[par].kid = idx; tree[par].nkids++;
            }
        }
    }
    tree_stack[ply] = idx;
    long long n0 = nodes;
    int s = negamax_inner(alpha, beta, depth);
    if (idx >= 0 && !stopped) {
        tree[idx].score = s;
        tree[idx].bound = s >= beta ? 1 : (s <= alpha ? 2 : 0);   /* 1 = cut early (at least this good), 2 = no better than */
        long long v = (long long)tree[idx].visits + (nodes - n0) + 1;
        tree[idx].visits = v > 2000000000LL ? 2000000000 : (int)v;
    }
    return s;
}

static void emit_tree(int depth, int score) {
    char buf[8];
    printf("info string vxtree {\"depth\":%d,\"score\":%d,\"nodes\":[", depth, score);
    for (int i = 0; i < tree_n; i++) {
        if (tree[i].move) move_to_uci(tree[i].move, buf); else buf[0] = 0;
        printf("%s[%d,\"%s\",%d,%d,%d,%d]", i ? "," : "", tree[i].parent, buf,
               i == 0 ? score : tree[i].score, i == 0 ? 0 : tree[i].bound, tree[i].visits, tree[i].ply);
    }
    printf("]}\n");
    fflush(stdout);
}

/* Lazy SMP: every thread runs its own iterative deepening on the same position and they all
   share one memory table. No thread waits for another. Helpers skip some depths (so they are
   not all busy with the same iteration), and what they write into the table makes the main
   thread's search faster and deeper. Only the main thread talks to the GUI and picks the move. */
static const int skip_size[20]  = { 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 4, 4, 4, 4, 4, 4, 4 };
static const int skip_phase[20] = { 0, 1, 0, 1, 2, 3, 0, 1, 2, 3, 4, 5, 0, 1, 2, 3, 4, 5, 6, 7 };

static long long total_nodes(void) {
    long long t = nodes;
    for (int i = 1; i < num_threads; i++) t += shared_nodes[i];
    return t;
}

/* Iterative deepening: search depth 1, 2, 3 ... until the time is used up. */
static int iterate(int max_depth) {
    char buf[8];
    int main_thread = my_tid == 0;
    int best = 0, score = 0;
    root_prev_best = 0;
    for (int depth = 1; depth <= max_depth; depth++) {
        if (!main_thread) {
            int i = (my_tid - 1) % 20;
            if (((depth + skip_phase[i]) / skip_size[i]) % 2) continue;
        }
        /* Aspiration window: the score rarely jumps between depths, so first search only a
           narrow window around the last score. If the real score is outside it, widen and retry. */
        int delta = 25, alpha = -INF, beta = INF;
        if (depth >= 5 && score > -MATE_BOUND && score < MATE_BOUND) { alpha = score - delta; beta = score + delta; }
        for (;;) {
            root_best = 0;
            score = negamax(alpha, beta, depth);
            if (root_best) best = root_best;
            root_prev_best = best;
            if (stopped) break;
            if (score <= alpha)     { alpha = score - delta > -INF ? score - delta : -INF; }   /* fail low */
            else if (score >= beta) { beta  = score + delta <  INF ? score + delta :  INF; }   /* fail high */
            else break;
            delta *= 2;
            if (delta > 800) { alpha = -INF; beta = INF; }
        }
        if (stopped) break;
        if (!main_thread) {
            if (score > MATE_BOUND || score < -MATE_BOUND) break;
            continue;
        }
        double elapsed = now_ms() - search_start;
        move_to_uci(best, buf);
        long long n = total_nodes();
        if (score > MATE_BOUND)       printf("info depth %d score mate %d nodes %lld time %.0f pv %s\n", depth, (MATE - score + 1) / 2, n, elapsed, buf);
        else if (score < -MATE_BOUND) printf("info depth %d score mate %d nodes %lld time %.0f pv %s\n", depth, -(MATE + score) / 2, n, elapsed, buf);
        else                          printf("info depth %d score cp %d nodes %lld time %.0f pv %s\n", depth, score, n, elapsed, buf);
        fflush(stdout);
        if (tree_on) emit_tree(depth, score);
        if (time_set && now_ms() > soft_time) break;     /* next depth would likely not finish */
        if (score > MATE_BOUND || score < -MATE_BOUND) break;   /* found a forced mate */
    }
    return best;
}

typedef struct { int tid, max_depth; Board pos; int rep_count; U64 rep[2048]; } HelperArg;

static void *helper_main(void *vp) {
    HelperArg *h = vp;
    my_tid = h->tid;
    pos = h->pos; rep_count = h->rep_count;
    memcpy(rep_table, h->rep, sizeof(U64) * (size_t)h->rep_count);
    nodes = 0; ply = 0;
    memset(killers, 0, sizeof(killers));
    memset(history_score, 0, sizeof(history_score));
    iterate(h->max_depth);
    shared_nodes[my_tid] = nodes;
    return NULL;
}

void search_position(int max_depth) {
    char buf[8];
    nodes = 0; stopped = 0; ply = 0; my_tid = 0;
    memset(killers, 0, sizeof(killers));
    memset(history_score, 0, sizeof(history_score));
    search_start = now_ms();
    for (int i = 0; i < MAX_THREADS; i++) shared_nodes[i] = 0;

    pthread_t th[MAX_THREADS];
    HelperArg *args[MAX_THREADS] = { 0 };
    int started[MAX_THREADS] = { 0 };
    for (int t = 1; t < num_threads; t++) {
        args[t] = malloc(sizeof(HelperArg));
        args[t]->tid = t; args[t]->max_depth = max_depth;
        args[t]->pos = pos; args[t]->rep_count = rep_count;
        memcpy(args[t]->rep, rep_table, sizeof(U64) * (size_t)rep_count);
        pthread_attr_t attr; pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 16u * 1024 * 1024);
        started[t] = pthread_create(&th[t], &attr, helper_main, args[t]) == 0;
        pthread_attr_destroy(&attr);
    }

    int best = iterate(max_depth);

    stopped = 1;                                   /* tell the helpers to finish, then wait for them */
    for (int t = 1; t < num_threads; t++) {
        if (started[t]) pthread_join(th[t], NULL);
        free(args[t]);
    }
    if (!best) {     /* safety net: always answer with some legal move */
        MoveList list; generate_moves(&list);
        for (int i = 0; i < list.count; i++) { Board b = pos; if (make_move(list.moves[i])) { best = list.moves[i]; pos = b; break; } }
    }
    move_to_uci(best, buf);
    printf("bestmove %s\n", buf);
    fflush(stdout);
}

/* =====================================================================
   Part 5: UCI - the language chess GUIs (like Cute Chess) speak
   ===================================================================== */
int parse_move(const char *text) {
    MoveList list; generate_moves(&list);
    for (int i = 0; i < list.count; i++) {
        char s[6]; move_to_uci(list.moves[i], s);
        if (strncmp(s, text, strlen(s)) == 0 && (text[strlen(s)] == 0 || text[strlen(s)] == ' ' || text[strlen(s)] == '\n'))
            return list.moves[i];
    }
    return 0;
}

int signature = 1;      /* UCI option Signature: always open with a knight move */
int sig_ply = -1;       /* half-moves played since the start position (-1 = unknown, position came from a FEN) */

void uci_position(char *line) {
    char *moves = strstr(line, " moves ");
    sig_ply = -1;
    if (strncmp(line, "position startpos", 17) == 0) { parse_fen(START_FEN); sig_ply = 0; }
    else {
        char *fen = strstr(line, "fen ");
        if (!fen) return;
        char buf[256]; fen += 4;
        size_t len = moves ? (size_t)(moves - fen) : strlen(fen);
        if (len > 255) len = 255;
        memcpy(buf, fen, len); buf[len] = 0;
        parse_fen(buf);
    }
    rep_count = 0;
    if (moves) {
        char *t = moves + 7;
        while (*t) {
            while (*t == ' ') t++;
            if (!*t || *t == '\n') break;
            int m = parse_move(t);
            if (!m) break;
            rep_table[rep_count++] = pos.hash;
            make_move(m);
            if (sig_ply >= 0) sig_ply++;
            while (*t && *t != ' ') t++;
        }
    }
}

void uci_go(char *line) {
    /* Signature opening: 1.Nf3 as White, 1...Nf6 as Black (only as the very first move of a game). */
    if (signature && ((sig_ply == 0 && pos.side == white) || (sig_ply == 1 && pos.side == black))) {
        const char *mv = sig_ply == 0 ? "g1f3" : "g8f6";
        if (parse_move(mv)) {
            printf("info string signature opening\nbestmove %s\n", mv);
            fflush(stdout);
            return;
        }
    }
    int depth = MAX_PLY - 1, movestogo = 30;
    double wtime = -1, btime = -1, winc = 0, binc = 0, movetime = -1;
    char *a;
    if ((a = strstr(line, "depth")))     depth = atoi(a + 6);
    if ((a = strstr(line, "wtime")))     wtime = atof(a + 6);
    if ((a = strstr(line, "btime")))     btime = atof(a + 6);
    if ((a = strstr(line, "winc")))      winc = atof(a + 5);
    if ((a = strstr(line, "binc")))      binc = atof(a + 5);
    if ((a = strstr(line, "movestogo"))) movestogo = atoi(a + 10);
    if ((a = strstr(line, "movetime")))  movetime = atof(a + 9);

    double now = now_ms(), alloc = -1;
    double left = pos.side == white ? wtime : btime, inc = pos.side == white ? winc : binc;
    if (movetime > 0) alloc = movetime - 20;
    else if (left > 0) {
        if (movestogo < 1) movestogo = 1;
        alloc = left / (movestogo + 2) + inc * 0.75;   /* keep a reserve: a few moves more than asked */
        if (alloc > left / 2) alloc = left / 2;
        alloc -= 30;                                   /* time for the GUI to pass messages */
    }
    if (alloc > 0 || movetime > 0 || left > 0) {
        if (alloc < 5) alloc = 5;
        time_set = 1;
        stop_time = now + alloc;
        soft_time = now + alloc * 0.5;
    } else time_set = 0;
    search_position(depth);
}

void uci_loop(void) {
    char line[8192];
    setvbuf(stdin, NULL, _IONBF, 0);
    parse_fen(START_FEN);
    rep_count = 0;
    while (fgets(line, sizeof(line), stdin)) {
        if (strncmp(line, "uci", 3) == 0 && (line[3] == '\n' || line[3] == 0 || line[3] == '\r')) {
            printf("id name VerXhess 7\nid author Claude and you\n"
                   "option name Hash type spin default 64 min 1 max 4096\n"
                   "option name Threads type spin default 1 min 1 max 64\n"
                   "option name Signature type check default true\n"
                   "option name ShowTree type check default false\nuciok\n"); fflush(stdout);
        } else if (strncmp(line, "isready", 7) == 0) {
            printf("readyok\n"); fflush(stdout);
        } else if (strncmp(line, "ucinewgame", 10) == 0) {
            tt_clear(); parse_fen(START_FEN); rep_count = 0;
        } else if (strncmp(line, "setoption", 9) == 0) {
            char *val = strstr(line, "value");
            if (strstr(line, "ShowTree")) tree_on = strstr(line, "true") != NULL;
            else if (strstr(line, "name Signature")) signature = strstr(line, "true") != NULL;
            else if (val && strstr(line, "name Threads")) {
                num_threads = atoi(val + 5);
                if (num_threads < 1) num_threads = 1;
                if (num_threads > MAX_THREADS) num_threads = MAX_THREADS;
            } else if (val && strstr(line, "name Hash")) {
                int mb = atoi(val + 5);
                if (mb < 1) mb = 1;
                if (mb > 4096) mb = 4096;
                tt_init(mb);
            }
        } else if (strncmp(line, "position", 8) == 0) {
            uci_position(line);
        } else if (strncmp(line, "go", 2) == 0) {
            uci_go(line);
        } else if (strncmp(line, "d", 1) == 0 && (line[1] == '\n' || line[1] == 0)) {
            print_board();
        } else if (strncmp(line, "quit", 4) == 0) {
            break;
        }
    }
}

/* =====================================================================
   Part 6: TEXEL TUNING - learning the evaluation numbers from game results
   ---------------------------------------------------------------------
   Idea: take many quiet positions from real games and the final result of each game
   (white won = 1, draw = 0.5, black won = 0). Turn the evaluation into a predicted
   winning chance with a sigmoid curve. Then nudge every number in params.h, over and over,
   in whichever direction makes the predictions match the real results better.
   ===================================================================== */
typedef struct { short idx; signed char count; } Feature;
#define MIN_USAGE 2000

static double sigmoid(double K, double eval) { return 1.0 / (1.0 + pow(10.0, -K * eval / 400.0)); }

int run_tuner(const char *file, int epochs) {
    FILE *f = fopen(file, "r");
    if (!f) { printf("cannot open %s\n", file); return 1; }
    long cap = 1 << 20, n = 0, fcap = 1 << 24, fn = 0;
    long *start = malloc(sizeof(long) * (cap + 1));
    unsigned char *phase = malloc(cap); float *result = malloc(sizeof(float) * cap);
    short *mop = malloc(sizeof(short) * cap); int *c_eval = malloc(sizeof(int) * cap);
    Feature *feat = malloc(sizeof(Feature) * fcap);
    char line[512];
    long read = 0, skipped = 0;
    time_set = 0; stopped = 0;
    while (fgets(line, sizeof(line), f)) {
        char *br = strchr(line, '[');
        if (!br) continue;
        double res = atof(br + 1);
        *br = 0;
        read++;
        parse_fen(line);
        ply = 0;
        /* only quiet positions: not in check, and no capture changes the evaluation */
        int in_check = is_attacked(lsb(pos.bitboards[pos.side == white ? K : k]), pos.side ^ 1);
        if (in_check || quiescence(-INF, INF) != evaluate()) { skipped++; continue; }
        trace_on = 1; int e = evaluate(); trace_on = 0;
        if (n == cap) {
            cap *= 2;
            start = realloc(start, sizeof(long) * (cap + 1)); phase = realloc(phase, cap);
            result = realloc(result, sizeof(float) * cap); mop = realloc(mop, sizeof(short) * cap);
            c_eval = realloc(c_eval, sizeof(int) * cap);
        }
        start[n] = fn;
        for (int i = 0; i < NPARAMS; i++) if (trace_count[i]) {
            if (fn == fcap) { fcap *= 2; feat = realloc(feat, sizeof(Feature) * fcap); }
            feat[fn].idx = i; feat[fn].count = trace_count[i]; fn++;
        }
        phase[n] = trace_phase; result[n] = res; mop[n] = trace_mop;
        c_eval[n] = pos.side == white ? e : -e;
        n++;
    }
    start[n] = fn;
    fclose(f);
    printf("read %ld positions, %ld quiet ones kept (%ld skipped)\n", read, n, skipped);
    if (n < 1000) { printf("too few positions\n"); return 1; }

    /* Numbers that show up in too few positions would just learn noise (wild values from a
       handful of games), so they stay frozen at their starting value. */
    long *usage = calloc(NPARAMS, sizeof(long));
    for (long q = 0; q < fn; q++) usage[feat[q].idx]++;
    int frozen = 0;
    for (int i = 0; i < NPARAMS; i++) if (usage[i] < MIN_USAGE) frozen++;
    printf("%d of %d numbers appear in fewer than %d positions and stay frozen\n", frozen, NPARAMS, MIN_USAGE);

    double *mg = malloc(sizeof(double) * NPARAMS), *eg = malloc(sizeof(double) * NPARAMS);
    for (int i = 0; i < NPARAMS; i++) { mg[i] = EP[i].mg; eg[i] = EP[i].eg; }
    double *E = malloc(sizeof(double) * n);

    #define COMPUTE_EVALS() \
        for (long j = 0; j < n; j++) { double a = 0, b = 0; \
            for (long q = start[j]; q < start[j + 1]; q++) { a += feat[q].count * mg[feat[q].idx]; b += feat[q].count * eg[feat[q].idx]; } \
            E[j] = (a * phase[j] + b * (24 - phase[j])) / 24.0 + mop[j]; }

    COMPUTE_EVALS();
    int max_diff = 0;   /* self-check: the tuner's copy of the evaluation must match the real one */
    for (long j = 0; j < n; j++) { int d = abs((int)E[j] - c_eval[j]); if (d > max_diff) max_diff = d; }
    printf("self-check: largest difference to the real evaluation = %d centipawns (should be 0 or 1)\n", max_diff);
    if (max_diff > 1) { printf("TUNER SELF-CHECK FAILED\n"); return 1; }

    /* Step 1: find K, the sigmoid's steepness that best fits the current numbers */
    double bestK = 1.0, bestErr = 1e9;
    for (double K = 0.3; K <= 3.0; K += 0.02) {
        double err = 0;
        for (long j = 0; j < n; j++) { double d = result[j] - sigmoid(K, E[j]); err += d * d; }
        err /= n;
        if (err < bestErr) { bestErr = err; bestK = K; }
    }
    double K = bestK;
    printf("K = %.2f, starting error = %.6f\n", K, bestErr);

    /* Step 2: gradient descent with Adam. Every round, work out for every number which
       direction lowers the error, then move it a small step that way. */
    double *gm = calloc(NPARAMS, sizeof(double)), *ge = calloc(NPARAMS, sizeof(double));
    double *m1 = calloc(2 * NPARAMS, sizeof(double)), *m2 = calloc(2 * NPARAMS, sizeof(double));
    double lr = 1.0, b1 = 0.9, b2 = 0.999, ln10 = log(10.0);
    for (int ep = 1; ep <= epochs; ep++) {
        memset(gm, 0, sizeof(double) * NPARAMS); memset(ge, 0, sizeof(double) * NPARAMS);
        double err = 0;
        COMPUTE_EVALS();
        for (long j = 0; j < n; j++) {
            double s = sigmoid(K, E[j]), d = s - result[j];
            err += d * d;
            double g = 2.0 * d * s * (1.0 - s) * K * ln10 / 400.0;
            double wm = g * phase[j] / 24.0, we = g * (24 - phase[j]) / 24.0;
            for (long q = start[j]; q < start[j + 1]; q++) { gm[feat[q].idx] += wm * feat[q].count; ge[feat[q].idx] += we * feat[q].count; }
        }
        err /= n;
        for (int i = 0; i < 2 * NPARAMS; i++) {
            double g = (i < NPARAMS ? gm[i] : ge[i - NPARAMS]) / n;
            m1[i] = b1 * m1[i] + (1 - b1) * g;
            m2[i] = b2 * m2[i] + (1 - b2) * g * g;
            double mh = m1[i] / (1 - pow(b1, ep)), vh = m2[i] / (1 - pow(b2, ep));
            if (usage[i % NPARAMS] < MIN_USAGE) continue;
            double step = lr * mh / (sqrt(vh) + 1e-12);
            if (i < NPARAMS) mg[i] -= step; else eg[i - NPARAMS] -= step;
        }
        if (ep % 50 == 0 || ep == 1) { printf("round %4d  error %.6f\n", ep, err); fflush(stdout); }
    }

    /* Step 3: write the new numbers into params_tuned.h, in the same layout as params.h */
    FILE *in = fopen("params.h", "r"), *out = fopen("params_tuned.h", "w");
    if (!in || !out) { printf("cannot open params.h / params_tuned.h\n"); return 1; }
    int idx = 0;
    while (fgets(line, sizeof(line), in)) {
        if (line[0] == ' ' && strstr(line, "{") && strstr(line, "},")) {   /* a row of number pairs */
            int cnt = 0; for (char *c = line; *c; c++) if (*c == '{') cnt++;
            fprintf(out, "   ");
            for (int c = 0; c < cnt; c++, idx++)
                fprintf(out, " {%4d,%4d},", (int)lround(mg[idx]), (int)lround(eg[idx]));
            fprintf(out, "\n");
        } else fputs(line, out);
    }
    fclose(in); fclose(out);
    printf("wrote %d numbers to params_tuned.h\n", idx);
    return 0;
}

int main(int argc, char **argv) {
    init_attacks();
    init_magics();
    init_zobrist();
    init_eval();
    init_lmr();
    tt_init(64);
    if (argc >= 2 && strcmp(argv[1], "test") == 0) return run_tests();
    if (argc >= 2 && strcmp(argv[1], "evaltest") == 0) return eval_symmetry_test();
#ifdef USE_SEE
    if (argc >= 2 && strcmp(argv[1], "seetest") == 0) {
        struct { const char *fen, *mv; int thr, expect; } t[] = {
            { "k7/8/8/3p4/4P3/8/8/K7 w - - 0 1", "e4d5", 100, 1 },
            { "k7/8/8/3p4/4P3/8/8/K7 w - - 0 1", "e4d5", 101, 0 },
            { "k7/8/2p5/3p4/4P3/8/8/K7 w - - 0 1", "e4d5", 0, 1 },
            { "k7/8/2p5/3p4/4P3/8/8/K7 w - - 0 1", "e4d5", 1, 0 },
            { "k7/8/2p5/3p4/8/8/3Q4/K7 w - - 0 1", "d2d5", 0, 0 },
            { "k7/8/2p5/3p4/8/8/3Q4/K7 w - - 0 1", "d2d5", -800, 1 },
            { "k7/8/2p5/3p4/8/8/3Q4/K7 w - - 0 1", "d2d5", -799, 0 },
            { "3r2k1/8/8/3p4/8/8/3R4/3R2K1 w - - 0 1", "d2d5", 100, 1 },      /* rook backed by a rook: wins the pawn */
            { "3r2k1/3r4/8/3p4/8/8/3R4/6K1 w - - 0 1", "d2d5", 0, 0 },        /* Rxd5 Rxd5 loses the rook for a pawn */
            { "k7/8/8/3n4/8/8/8/K2R4 w - - 0 1", "d1d5", 320, 1 },            /* free knight */
            { "k7/8/4p3/3n4/8/8/8/K2R4 w - - 0 1", "d1d5", 0, 0 },            /* rook takes knight guarded by a pawn: R for N is -180 */
            { "k7/8/4p3/3n4/8/8/8/K2R4 w - - 0 1", "d1d5", -180, 1 },
        };
        int bad = 0;
        for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
            parse_fen(t[i].fen);
            int m = parse_move(t[i].mv);
            int got = m ? see_ge(m, t[i].thr) : -1;
            if (got != t[i].expect) { printf("FAIL %u: %s %s thr %d got %d want %d\n", i, t[i].fen, t[i].mv, t[i].thr, got, t[i].expect); bad++; }
        }
        printf(bad ? "SEE TEST FAILED\n" : "SEE TEST PASSED\n");
        return bad;
    }
#endif
    if (argc >= 2 && strcmp(argv[1], "magictest") == 0) return magic_test();
    if (argc >= 3 && strcmp(argv[1], "tune") == 0) return run_tuner(argv[2], argc >= 4 ? atoi(argv[3]) : 1000);
    if (argc >= 2 && strcmp(argv[1], "hashtest") == 0) {
        const char *fens[] = { START_FEN,
            "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1",
            "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1",
            "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1" };
        for (int i = 0; i < 4; i++) { parse_fen(fens[i]); hash_walk(4); }
        printf("%s (%lld wrong fingerprints)\n", hash_errors ? "HASH TEST FAILED" : "HASH TEST PASSED", hash_errors);
        return hash_errors ? 1 : 0;
    }
    if (argc >= 3 && strcmp(argv[1], "perft") == 0) {
        parse_fen(argc >= 4 ? argv[3] : START_FEN);
        print_board();
        int depth = atoi(argv[2]);
        double t0 = now_seconds();
        long long n = perft(depth);
        double t = now_seconds() - t0;
        printf("perft %d: %lld positions in %.2f s (%.0f per second)\n", depth, n, t, n / t);
        return 0;
    }
    uci_loop();
    free(tt);
    return 0;
}
