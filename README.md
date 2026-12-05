<p align="center"><img src="assets/logo.png" alt="VerXhess 6" width="480"></p>

# VerXhess

VerXhess ("VERKS-hess", Vx for short) is a UCI chess engine written from scratch in a single C file. It was written together with Claude (Anthropic) as a learning project, and it is free software under the GPL-3.0.

It has no GUI of its own. Use it with any UCI chess GUI, for example Cute Chess or Arena.

## Build

You need a C compiler (gcc or clang) and make.

```
make
make test
```

Or by hand: `gcc -O2 -Wall -o verxhess verxhess.c -lm`

`make test` runs the move generator against known perft numbers, the hashing, the evaluation symmetry and the magic bitboard checks. All of them should pass.

## Use

- `./verxhess` with no arguments talks UCI. Add that file as an engine in your GUI.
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

There is no official rating. In its own testing (cutechess-cli, many games on one machine), each change had to beat the previous version. Against Stockfish with its strength deliberately limited it won comfortably at the lower levels, and it loses to full-strength Stockfish. Results against a weakened Stockfish overstate real strength, so treat them as a rough guide only.

## Training data

The tuned values in `params.h` were fitted on a public set of quiet, labeled positions (the Zurichess set). That data file is not included in this repository. `tools/pgn2data.py` turns PGN games into the same file format if you want to tune on your own games.

## Files

- `verxhess.c` - the whole engine
- `params.h` - the tuned evaluation parameters
- `tools/` - the PGN-to-data script and a small opening set for testing
- `games/` - a sample game
- `assets/` - logo and icons

## License

GPL-3.0-or-later. See `LICENSE`. The logo in `assets/` was made with Gemini.

# Info
VerXhess was made inside of the Operating System Linux Arch.
It was made in about 1 day.

