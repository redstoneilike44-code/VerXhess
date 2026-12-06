<p align="center"><img src="assets/logo7.png" alt="VerXhess" width="480"></p>

# VerXhess

VerXhess ("VERKS-hess", Vx for short) is a UCI chess engine written from scratch in a single C file. It was written together with Claude (Anthropic) as a learning project, and it is free software under the GPL-3.0.

It has no GUI of its own. Use it with any UCI chess GUI, for example Cute Chess or Arena.

## Build

You need a C compiler (gcc or clang) and make.

```
make
make test
```

Or by hand: `gcc -O2 -Wall -o verxhess verxhess.c -lm -pthread`

`make test` runs the move generator against known perft numbers, the hashing, the evaluation symmetry and the magic bitboard checks. All of them should pass.

## Use

- `./verxhess` with no arguments talks UCI. Add that file as an engine in your GUI.
- UCI options: `Threads` (1 to 64, default 1) searches on several CPU cores at once (Lazy SMP: the threads share one hash table), `Hash` (megabytes, default 64) sets the size of the hash table, `Signature` (on by default) makes it always open with a knight move, 1.Nf3 as White and 1...Nf6 as Black, and `ShowTree` feeds the live tree viewer.
- `./verxhess perft 5` counts move sequences to a given depth.
- `./verxhess tune <data> [rounds]` runs the Texel tuner on a file of positions (see below).

## What is inside

- Bitboard board with magic bitboards (magics are found at startup) and legal move generation
- Zobrist hashing and a transposition table
- Negamax with alpha-beta (PVS), iterative deepening and aspiration windows
- Null move pruning, reverse futility, futility pruning, late move reductions, check extensions
- Killer moves, history heuristic, MVV-LVA move ordering, quiescence search
- Tapered evaluation (PeSTO-style piece-square tables) with pawn structure, mobility, rook files, bishop pair, pawn shield and king danger terms
- A built-in Texel tuner that fits the evaluation parameters to labeled positions; the result goes in `params.h`

## Strength

There is no official rating. In its own testing (cutechess-cli, many games on one machine), each change had to beat the previous version.

Measured with cutechess-cli at 20 s + 0.2 s per move, one thread each, against Stockfish 19 with its strength limited (UCI_Elo): VerXhess won clearly at the 2400 and 2600 settings (20 games each) and lost at 2800 (13 wins, 36 losses, 11 draws in 60 games). That puts it at roughly 2650 on Stockfish's own scale, give or take about 90. This is not a FIDE, Lichess or chess.com rating, the games are very fast, and results against a weakened Stockfish overstate real strength, so treat it as a rough guide only. It loses to full-strength Stockfish.

Threads: 4 threads beat 1 thread by 31 wins, 16 losses and 33 draws over 80 games at 10 s + 0.1 s per move (about +66 Elo, plus or minus 59).

## Live tree viewer

`tools/viewer.py` opens VerXhess as a small app: you play against Vx in its own window while a map of its search tree is drawn live. It needs only Python 3.

```
make
python3 tools/viewer.py
python3 tools/viewer.py --install-launcher
```

The last command is optional and adds VerXhess, with its logo, to your Linux application menu. The window is a Chromium-style app window (Chromium, Chrome, Brave, Edge or Vivaldi, whichever is installed), or a pywebview window if that package is installed. If neither exists, your normal browser opens the page (`--browser` forces this). Closing the window stops the viewer.

Each circle is a position the engine searched and each line is a move. Bigger circles mean more positions searched below them, color shows who is better (cyan is good for Vx, orange is bad), a filled circle is an exact score and a ring is a line that was cut off early by alpha-beta, and the yellow line is Vx's main line. Hover over a circle to see the line and its score. You can also choose to watch Vx play itself.

The engine produces the data itself: with the UCI option `ShowTree` set to true it prints `info string vxtree {...}` after every finished depth. The option is off by default and does not change the search.

## Training data

The tuned values in `params.h` were fitted on a public set of quiet, labeled positions (the Zurichess set). That data file is not included in this repository. `tools/pgn2data.py` turns PGN games into the same file format if you want to tune on your own games.

## Files

- `verxhess.c` - the whole engine
- `params.h` - the tuned evaluation parameters
- `tools/` - the live tree viewer, the PGN-to-data script and a small opening set for testing
- `games/` - a sample game
- `assets/` - logo and icons

## License

GPL-3.0-or-later. See `LICENSE`. The logo in `assets/` was made with Gemini. `tools/chess.js` is the chess.js library by Jeff Hlywa (BSD-2-Clause, see `tools/chess.js-LICENSE`).

# Info
VerXhess was made inside of the Operating System Linux Arch.
It was made in about 1 day.
