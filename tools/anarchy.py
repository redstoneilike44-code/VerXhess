#!/usr/bin/env python3
"""
anarchy.py - a referee that ALLOWS illegal moves.

Normal chess GUIs (Cute Chess, Arena, Lichess) end the game when an engine plays an
illegal move. This referee does not: whatever move an engine sends is done on the board
(a pawn teleporting, a knight flying across the board, a king walking into check ...).
After every move both engines get the new position as a FEN, so they never see the
illegal move itself, only the strange position it made.

The game ends when:
  - a king is captured (possible here, because illegal moves can leave a king in check)
  - checkmate or stalemate
  - not enough material to mate
  - the move limit is reached

Usage (from the repo folder):
  ~/chess-env/bin/python tools/anarchy.py
  ~/chess-env/bin/python tools/anarchy.py --illegal 50 --bb-black --delay 0.5

Needs python-chess (already in ~/chess-env, which Blunderbuss uses).
Copyright (C) 2026 redstoneilike44-code. GPL-3.0-or-later.
"""
import argparse
import os
import subprocess
import sys
import time

import chess

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)


class Engine:
    def __init__(self, name, cmd, options):
        self.name = name
        self.p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL, text=True, bufsize=1)
        self.send("uci")
        self.wait_for("uciok")
        for k, v in options.items():
            self.send("setoption name %s value %s" % (k, v))
        self.send("isready")
        self.wait_for("readyok")

    def send(self, line):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()

    def wait_for(self, word):
        lines = []
        while True:
            line = self.p.stdout.readline()
            if not line:                       # the engine died
                raise RuntimeError(self.name + " crashed")
            line = line.strip()
            lines.append(line)
            if line.startswith(word):
                return lines

    def best_move(self, fen, movetime):
        self.send("position fen " + fen)
        self.send("go movetime %d" % movetime)
        lines = self.wait_for("bestmove")
        parts = lines[-1].split()
        return parts[1] if len(parts) > 1 else "0000"

    def quit(self):
        try:
            self.send("quit")
            self.p.wait(timeout=2)
        except Exception:
            self.p.kill()


def do_move(board, uci):
    """Play any move, legal or not. Returns (move, was_legal, captured_piece)."""
    move = chess.Move.from_uci(uci)
    legal = move in board.legal_moves
    piece = board.piece_at(move.from_square)
    captured = board.piece_at(move.to_square)
    # a pawn that lands on the first or last rank becomes a queen (also when it teleported there)
    if piece and piece.piece_type == chess.PAWN and chess.square_rank(move.to_square) in (0, 7) \
            and move.promotion is None:
        move = chess.Move(move.from_square, move.to_square, promotion=chess.QUEEN)
    if captured and captured.color == board.turn:
        captured = None                        # it "captured" its own piece: just gone, not a win
    board.push(move)                           # push() does not check legality, which is the point
    return move, legal, captured


def main():
    ap = argparse.ArgumentParser(description="A chess referee that lets illegal moves happen.")
    ap.add_argument("--illegal", type=int, default=30, help="Blunderbuss IllegalChance in percent (default 30)")
    ap.add_argument("--bb-black", action="store_true", help="Blunderbuss plays Black (default: White)")
    ap.add_argument("--vx-time", type=int, default=300, help="VerXhess think time per move in ms (default 300)")
    ap.add_argument("--delay", type=float, default=0.3, help="pause between moves in seconds (default 0.3)")
    ap.add_argument("--max-moves", type=int, default=150, help="stop after this many moves per side")
    ap.add_argument("--vx", default=os.path.join(REPO, "verxhess"), help="path to the VerXhess binary")
    args = ap.parse_args()

    bb = Engine("Blunderbuss", [sys.executable, os.path.join(HERE, "blunderbuss.py")],
                {"IllegalChance": args.illegal, "IllegalEndsGame": "true"})
    vx = Engine("VerXhess", [args.vx], {"Hash": 64})

    white, black = (vx, bb) if args.bb_black else (bb, vx)
    board = chess.Board()
    illegal_count = 0
    result, reason = "*", "move limit reached"
    log = []

    print("%s (White) vs %s (Black), illegal moves allowed\n" % (white.name, black.name))
    try:
        while board.fullmove_number <= args.max_moves:
            # anarchy rules first: engines cannot handle these positions, so the referee decides
            for color in (chess.WHITE, chess.BLACK):
                if board.king(color) is None:      # it "captured" its own king with an illegal move
                    result = "0-1" if color == chess.WHITE else "1-0"
                    reason = ("White" if color == chess.WHITE else "Black") + " lost its own king"
            if result != "*":
                break
            enemy_king = board.king(not board.turn)
            if board.is_attacked_by(board.turn, enemy_king):
                # the opponent left its king hanging (only possible after an illegal move): take it
                eng = white if board.turn == chess.WHITE else black
                line = "%-7s %-12s takes the king!   KING CAPTURED" % (
                    "%d.%s" % (board.fullmove_number, "" if board.turn == chess.WHITE else ".."), eng.name)
                print(line)
                log.append(line)
                result = "1-0" if board.turn == chess.WHITE else "0-1"
                reason = "king captured"
                break
            if board.is_checkmate():
                result = "0-1" if board.turn == chess.WHITE else "1-0"
                reason = "checkmate"
                break
            if board.is_stalemate():
                result, reason = "1/2-1/2", "stalemate"
                break
            if board.is_insufficient_material():
                result, reason = "1/2-1/2", "not enough material"
                break

            eng = white if board.turn == chess.WHITE else black
            fen = board.fen()
            uci = eng.best_move(fen, 100 if eng is bb else args.vx_time)
            if uci in ("0000", "(none)"):
                result = "0-1" if board.turn == chess.WHITE else "1-0"
                reason = eng.name + " found no move"
                break

            num = "%d.%s" % (board.fullmove_number, "" if board.turn == chess.WHITE else "..")
            san = board.san(chess.Move.from_uci(uci)) if chess.Move.from_uci(uci) in board.legal_moves else uci
            mover = board.turn
            move, legal, captured = do_move(board, uci)
            line = "%-7s %-12s %s" % (num, eng.name, san)
            if not legal:
                illegal_count += 1
                line += "   <-- ILLEGAL!"
            if captured and captured.piece_type == chess.KING:
                line += "   KING CAPTURED"
            print(line)
            log.append(line)
            if not legal:
                print(board.unicode(invert_color=True, empty_square="."))
                print()
            if captured and captured.piece_type == chess.KING:
                result = "1-0" if mover == chess.WHITE else "0-1"
                reason = "king captured"
                break
            time.sleep(args.delay)
    except RuntimeError as e:
        reason = str(e)
    finally:
        bb.quit()
        vx.quit()

    print("\nFinal position:")
    print(board.unicode(invert_color=True, empty_square="."))
    print("FEN:", board.fen())
    summary = "Result: %s (%s), %d illegal moves happened" % (result, reason, illegal_count)
    print(summary)
    with open("anarchy_last_game.txt", "w") as f:
        f.write("\n".join(log) + "\n\n" + str(board) + "\nFEN: " + board.fen() + "\n" + summary + "\n")
    print("Saved to anarchy_last_game.txt")


if __name__ == "__main__":
    main()
