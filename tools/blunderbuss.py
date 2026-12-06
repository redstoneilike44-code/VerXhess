#!/usr/bin/env python3
"""
Blunderbuss - the worst chess engine in the world (a joke engine).

It talks UCI like any engine, so Cute Chess can play it. What it does:
  - It looks one move ahead and plays the move that loses the most material.
  - It never plays a checkmate if it can help it.
  - With a chance you can set (option IllegalChance), it plays an ILLEGAL move instead
    (a piece that cannot move like that, a king that teleports ...). Cute Chess then
    declares it the loser, which is the whole joke.

Needs the python-chess library (the same one LearningBot uses, in ~/chess-env).
Copyright (C) 2026 redstoneilike44-code. GPL-3.0-or-later.
"""
import random
import sys

import chess

VALUE = {chess.PAWN: 1, chess.KNIGHT: 3, chess.BISHOP: 3, chess.ROOK: 5, chess.QUEEN: 9, chess.KING: 0}

illegal_chance = 8      # percent of moves that are illegal on purpose
illegal_ends_game = False   # False: show the illegal move it tried, then play a legal move instead
board = chess.Board()
rng = random.Random()


def material(b, color):
    """Material balance from the point of view of 'color'."""
    total = 0
    for piece_type, v in VALUE.items():
        total += v * (len(b.pieces(piece_type, color)) - len(b.pieces(piece_type, not color)))
    return total


def badness(b, move):
    """How good this move is for the opponent. Higher = worse move, which is what we want."""
    me = b.turn
    b.push(move)
    try:
        if b.is_checkmate():
            return -1000                      # never give checkmate if we can avoid it
        # the opponent's best reply, judged by material only
        best_for_opponent = -999
        for reply in b.legal_moves:
            b.push(reply)
            score = -material(b, me)         # opponent's material balance
            if b.is_checkmate():
                score = 999                   # being mated is the worst of all
            b.pop()
            if score > best_for_opponent:
                best_for_opponent = score
        if best_for_opponent == -999:        # no replies: stalemate, which is a draw: not that bad
            return 0
        return best_for_opponent
    finally:
        b.pop()


def worst_move(b):
    moves = list(b.legal_moves)
    scored = [(badness(b, m) + rng.random() * 0.5, m) for m in moves]
    scored.sort(key=lambda t: t[0], reverse=True)
    return scored[0][1]


def illegal_move(b):
    """A move that looks like chess but is not allowed."""
    legal = {m.uci() for m in b.legal_moves}
    mine = [sq for sq in chess.SQUARES if b.piece_at(sq) and b.piece_at(sq).color == b.turn]
    for _ in range(200):
        src = rng.choice(mine)
        dst = rng.choice(chess.SQUARES)
        uci = chess.square_name(src) + chess.square_name(dst)
        if src != dst and uci not in legal:
            return uci
    return "a1a1"


def go():
    m = worst_move(board)
    if rng.random() * 100 < illegal_chance:
        uci = illegal_move(board)
        if illegal_ends_game:             # send the illegal move for real: the GUI ends the game
            print("info string oops", flush=True)
            print("bestmove " + uci, flush=True)
            return
        # otherwise only announce the attempt, in the thinking output, and play a legal move
        print("info depth 1 score cp 0 pv " + uci, flush=True)
        print("info string OOPS, tried the illegal move " + uci + " but played " + m.uci() + " instead", flush=True)
        print("bestmove " + m.uci(), flush=True)
        return
    print("info depth 1 score cp 0 pv " + m.uci(), flush=True)
    print("bestmove " + m.uci(), flush=True)


def set_position(tokens):
    global board
    if tokens[0] == "startpos":
        board = chess.Board()
        rest = tokens[1:]
    else:                                   # "fen <6 fields> [moves ...]"
        board = chess.Board(" ".join(tokens[1:7]))
        rest = tokens[7:]
    if rest and rest[0] == "moves":
        for uci in rest[1:]:
            board.push_uci(uci)


def main():
    global illegal_chance, illegal_ends_game
    for line in sys.stdin:
        tokens = line.split()
        if not tokens:
            continue
        cmd = tokens[0]
        if cmd == "uci":
            print("id name Blunderbuss (the worst engine)")
            print("id author Claude and you")
            print("option name IllegalChance type spin default 8 min 0 max 100")
            print("option name IllegalEndsGame type check default false")
            print("uciok", flush=True)
        elif cmd == "isready":
            print("readyok", flush=True)
        elif cmd == "setoption":
            if "IllegalChance" in tokens and "value" in tokens:
                illegal_chance = max(0, min(100, int(tokens[tokens.index("value") + 1])))
            elif "IllegalEndsGame" in tokens and "value" in tokens:
                illegal_ends_game = tokens[tokens.index("value") + 1] == "true"
        elif cmd == "ucinewgame":
            pass
        elif cmd == "position":
            set_position(tokens[1:])
        elif cmd == "go":
            go()
        elif cmd == "quit":
            break


if __name__ == "__main__":
    main()
