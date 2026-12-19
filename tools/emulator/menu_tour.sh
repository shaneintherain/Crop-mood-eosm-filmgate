#!/bin/sh
# usage: menu_tour.sh OUTDIR CARD   -> OUTDIR/tour.png (every FilmGate menu page)
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$1; CARD=$2
D="key:down"
KEYGAP=1.0 "$HERE/menu_walk.sh" "$OUT" "$CARD" \
  tab:Expo shot:p01 \
  tab:Overlay shot:p02 \
  tab:Movie shot:p03 $D $D $D $D $D $D $D shot:p04 $D $D $D $D $D $D shot:p05 \
  tab:Settings shot:p06 $D $D $D $D $D $D $D shot:p07 $D $D $D $D $D $D shot:p08 $D shot:p09 \
  | grep -v "^shot\|^tab"
python3 - "$OUT" <<'PY'
import sys, glob
from PIL import Image
out = sys.argv[1]
fs = sorted(glob.glob(out + '/p*.png'))
ims = [Image.open(f).convert('RGB') for f in fs]
w, h = ims[0].size; cols = 3; rows = (len(ims) + cols - 1) // cols
S = Image.new('RGB', (cols * w + (cols - 1) * 6, rows * h + (rows - 1) * 6), (60, 60, 60))
for i, im in enumerate(ims):
    S.paste(im, ((i % cols) * (w + 6), (i // cols) * (h + 6)))
S = S.resize((S.width // 2, S.height // 2), Image.LANCZOS)
S.save(out + '/tour.png'); print('tour', len(ims), 'pages ->', out + '/tour.png')
PY
