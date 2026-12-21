Computer-side tests (not part of the camera build)

Run:   sh tests/run.sh        (needs gcc and python3)

What is checked:
 - film_tests.c      the Film Format table (shape, sizes, alignment, bottom-bar text)
 - settings_tests.c  the saved-settings table, range checks and version migrations
 - ltc_tests.c       the timecode decoder, fed with generated LTC audio
 - thumb_tests.c     playback gallery thumbnails: raw unpacking (10/12/14-bit), picture
                     shape after desqueeze, tone, and the length / size texts

The tests copy the real code out of the camera source, so they test what is built.
They cannot test anything that needs the camera (display, recording, buttons).
