#!/bin/sh
set -eu
export GDK_BACKEND=x11 GTK_A11Y=none
binary=${1:-./via-lite}
screenshot=${2:-./example.png}
"$binary" --software --private about:blank &
browser=$!
trap 'kill "$browser" 2>/dev/null || :; wait "$browser" 2>/dev/null || :' EXIT
blank=$(xdotool search --sync --onlyvisible --pid "$browser" --name '^Via Lite$' | head -n 1)
xdotool windowfocus "$blank"
xdotool key ctrl+l
xdotool type 'https://example.com/'
xdotool key Return
for sec in $(seq 1 100); do
    if window=$(xdotool search --onlyvisible --name '^Example Domain.*Via Lite$' 2>/dev/null | head -n 1) && [ -n "$window" ]; then
        printf 'PAGE_TITLE='; xdotool getwindowname "$window"
        import -window "$window" "$screenshot"
        xdotool windowfocus "$window"
        xdotool key ctrl+l
        xdotool type 'about:blank'
        xdotool key Return
        for attempt in $(seq 1 25); do
            if [ "$(xdotool getwindowname "$window" 2>/dev/null)" = 'Via Lite' ]; then
                xdotool key alt+Left
                for back_attempt in $(seq 1 25); do
                    case "$(xdotool getwindowname "$window" 2>/dev/null)" in 'Example Domain'*) break;; esac
                    sleep .2
                done
                case "$(xdotool getwindowname "$window")" in 'Example Domain'*) printf 'BACK_TITLE='; xdotool getwindowname "$window";; *) echo 'Back navigation failed'; exit 1;; esac
                xdotool key ctrl+q
                for exit_attempt in $(seq 1 25); do
                    if ! kill -0 "$browser" 2>/dev/null; then wait "$browser"; printf 'EXIT=0\n'; exit 0; fi
                    sleep .2
                done
                echo 'Timed out closing the browser'; exit 1
            fi
            sleep .2
        done
        echo 'Timed out navigating to blank page'; exit 1
    fi
    kill -0 "$browser" 2>/dev/null || break
    sleep .2
done
echo 'Timed out waiting for Example Domain'; exit 1
