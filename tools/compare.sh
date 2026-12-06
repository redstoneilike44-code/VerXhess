#!/bin/bash
# Is NEW stronger than OLD?  Usage (from the repo folder):
#   tools/compare.sh ./verxhess_v7 ./verxhess_new [max rounds]
# Plays fast games (10 s + 0.1 s), one thread each, 7 games at a time, and stops
# by itself when the result is clear (SPRT: tests for a gain of +8 Elo or more).
# "H1 was accepted" means NEW is better, "H0 was accepted" means it is not.
OLD=${1:?need the old engine}; NEW=${2:?need the new engine}; ROUNDS=${3:-300}
cutechess-cli \
  -engine name=new cmd="$NEW" -engine name=old cmd="$OLD" \
  -each proto=uci tc=5+0.05 option.Hash=32 option.Threads=1 \
  -openings file=tools/openings.epd format=epd order=random \
  -games 2 -rounds "$ROUNDS" -repeat -concurrency 7 \
  -sprt elo0=0 elo1=15 alpha=0.1 beta=0.1 -ratinginterval 50 2>&1 \
  | grep --line-buffered -E "Elo diff|SPRT|Finished match"
