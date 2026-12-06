#!/bin/bash
# Starts Blunderbuss as a UCI engine, for chess GUIs like Cute Chess.
exec "$HOME/chess-env/bin/python" "$(dirname "$(readlink -f "$0")")/blunderbuss.py"
