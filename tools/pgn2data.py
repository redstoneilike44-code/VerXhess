"""Turn self-play games (PGN) into training data for the Texel tuner.
Every position of every game gets written with the game's final result:
    <FEN> [1.0]   white won
    <FEN> [0.5]   draw
    <FEN> [0.0]   black won
Usage: python pgn2data.py games.pgn data.txt"""
import sys, chess.pgn

results = {"1-0": "1.0", "0-1": "0.0", "1/2-1/2": "0.5"}
games = positions = 0
with open(sys.argv[1]) as f, open(sys.argv[2], "w") as out:
    while True:
        game = chess.pgn.read_game(f)
        if game is None:
            break
        res = results.get(game.headers.get("Result"))
        if res is None:          # unfinished game: no result to learn from
            continue
        games += 1
        board = game.board()
        for move in game.mainline_moves():
            board.push(move)
            if not board.is_game_over():
                out.write(f"{board.fen()} [{res}]\n")
                positions += 1
        if games % 1000 == 0:
            print(f"{games} games, {positions} positions", flush=True)
print(f"done: {games} games, {positions} positions")
