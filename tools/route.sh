#!/bin/sh
# Scripted test routes (LARECOMP_INPUT button presses by frame), for checking the game's scenes and screenshots.
# Usage: tools/route.sh <route> [seconds] [screenshot frames, comma separated]
#   menus       existing save: title -> hotel room -> casino (the locked Roulette game)        ~160 s
#   volleyball  fresh save: opening movie, Kasumi's arrival, Niki Beach -> Beach Volleyball     ~420 s
#   relax       fresh save: as volleyball but Relax (the shower scene), evening, night           ~330 s
#   momiji      fresh save: as relax, with Momiji picked on the character select                ~330 s
#   marie       fresh save: as relax, with Marie Rose picked (RIGHT five times)                ~330 s
#   pick        as marie, RIGHT PICK_RIGHTS times (Kasumi 0, Momiji 1, Leifang 2, Hitomi 3, Helena 4,
#               Marie Rose 5, Honoka 6, Nyotengu 7, Misaki 8, Kokoro 9, Ayane 10)
#   select      fresh save: the opening, then the character select screen left idle            ~190 s
#   select-walk fresh save: the character select, RIGHT every 60 frames (who is where)          ~200 s
# Fresh-save routes move save/ aside first and put it back afterwards (the game autosaves).
# Frames are presented frames (30 fps); load times shift them a little between runs.
cd "$(dirname "$0")/.." || exit 1
route=$1 secs=$2 shots=$3
seq_presses() {  # <button> <from> <step> <to>
    for f in $(seq "$2" "$3" "$4"); do printf ',%s:%s:8' "$f" "$1"; done
}
fresh=0
case "$route" in
menus)
    in="400:A:10,1000:A:10,1300:A:10,1700:A:10,2100:A:10,2500:A:10,2900:A:10,3300:A:10,3700:B:10,4100:B:10,4500:B:10,4900:A:10"
    : "${secs:=160}" ;;
volleyball)
    fresh=1
    in="400:A:10,1100:A:10,1600:A:10,1800:A:10$(seq_presses A 2300 120 5900)"
    for f in $(seq 6020 120 6740); do in="$in,$((f - 50)):DOWN:8,$f:A:8"; done  # (the location menu: Beach Volleyball)
    in="$in,6900:B:8,7100:B:8$(seq_presses A 7300 45 12000)"                     # (the tutorial's Start Game, then play)
    : "${secs:=420}" ;;
relax)
    fresh=1
    in="400:A:10,1100:A:10,1600:A:10,1800:A:10$(seq_presses A 2300 120 9500)"
    : "${secs:=330}" ;;
momiji)  # (as relax, but Momiji: RIGHT once on the character select, ready from ~frame 3960, then on)
    fresh=1
    in="400:A:10,1100:A:10,1600:A:10,1800:A:10$(seq_presses A 2300 120 3740),4000:RIGHT:8$(seq_presses A 4100 120 9500)"
    : "${secs:=330}" ;;
marie|pick)  # (as momiji, RIGHT five times (or PICK_RIGHTS), 60 frames apart: faster ones get lost)
    fresh=1
    in="400:A:10,1100:A:10,1600:A:10,1800:A:10$(seq_presses A 2300 120 3740)$(seq_presses RIGHT 4000 60 $((4000 + 60 * (${PICK_RIGHTS:-5} - 1))))"
    in="$in$(seq_presses A $((4120 + 60 * ${PICK_RIGHTS:-5})) 120 9500)"
    : "${secs:=330}" ;;
select)  # (the character select screen left idle from ~frame 3800: its rotating backgrounds, for 60 fps checks)
    fresh=1
    in="400:A:10,1100:A:10,1600:A:10,1800:A:10$(seq_presses A 2300 120 3740)"
    : "${secs:=190}" ;;
select-walk)  # (the character select, then RIGHT every 60 frames from 3900: screenshot each to see who is where)
    fresh=1
    in="400:A:10,1100:A:10,1600:A:10,1800:A:10$(seq_presses A 2300 120 3740)$(seq_presses RIGHT 3900 60 4500)"
    : "${secs:=200}" ;;
*)
    sed -n '2,12p' "$0"; exit 1 ;;
esac
if [ "$fresh" = 1 ]; then
    rm -rf save.route-backup
    [ -d save ] && mv save save.route-backup
fi
[ -n "$shots" ] && export LARECOMP_SHOT_AT="$shots"
# The presses are timed in 30 fps frames: 30 fps unless LARECOMP_FPS says otherwise (not larecomp.ini's fps60); at 60
# or 120 fps their frames and lengths are doubled or quadrupled (screenshot frames are not).
export LARECOMP_FPS="${LARECOMP_FPS:-30}"
# Your own keyboard, mouse and controllers work during a route too, so you can take over or help (the runtime ignores
# them in scripted runs unless told otherwise). A press of yours shifts the route's timing: LARECOMP_NO_USER_INPUT=1
# keeps a run strictly scripted.
export LARECOMP_NO_USER_INPUT="${LARECOMP_NO_USER_INPUT:-0}"
k=$((LARECOMP_FPS >= 120 ? 4 : LARECOMP_FPS >= 60 ? 2 : 1))
[ "$k" -gt 1 ] && in=$(echo "$in" | awk -F, -v OFS=, -v k="$k" '{for (i = 1; i <= NF; i++) { split($i, p, ":"); $i = p[1] * k ":" p[2] ":" p[3] * k }; print}')
LARECOMP_INPUT="$in" tools/run.sh "$secs"
if [ "$fresh" = 1 ]; then
    rm -rf save
    [ -d save.route-backup ] && mv save.route-backup save
fi
