# Focus pixel maps for MLV App

MLV App removes the EOS M's focus pixels with a map named after the raw
readout size (`80000331_<width>x<height>.fpm`). The FilmGate formats that use
a new readout size need these maps:

| Map | Readout | Formats |
| --- | --- | --- |
| `80000331_1144x2119.fpm` | 1x3 Narrow (1072x2090, V10) | 1" Actual |
| `80000331_1144x2243.fpm` | 1x3 Narrow (1072x2214, before V10) | 1" Actual (and Super 16, 16mm Actual, 1" 16:9 before V10) |
| `80000331_1144x1909.fpm` | 1x3 Short (1072x1880, V10) | 16mm Actual; Super 16 Actual, 16:9 and 1.85:1 Crop; 1" 16:9 Crop |
| `80000331_1672x1309.fpm` | 1:1 Narrow (1600x1280) | 1/2" 4:3 (and 1/2" 16:9, Super 8, 8mm, 1/3", 1/4" before V10) |
| `80000331_1176x1101.fpm` | 1:1 Small (1104x1072, V10) | 8mm, 1/4" |
| `80000331_1208x1101.fpm` | 1:1 Small 4:3 (1136x1072, V10) | 1/3" |
| `80000331_1672x1269.fpm` | 1:1 Medium (1600x1072, V10: 168 more rows read below) | Super 8; 1/2" 16:9 Crop |
| `80000331_1672x1101.fpm` | 1:1 Medium (1600x1072, V10 test builds) | Super 8; 1/2" 16:9 Crop (clips from earlier builds) |
| `80000331_2152x1421.fpm` | 1:1 Large (2080x1392, V10) | 2/3" 16:9 Crop |
| `80000331_2552x1235.fpm` | 1:1 Wide (2480x1206, V10) | 16mm 2.35:1 Crop |
| `80000331_2952x1299.fpm` | 1:1 Tall (2880x1270, V10) | Super 16 2.35:1 Crop |
| `80000331_2952x1337.fpm` | 1:1 Tall (2880x1308, V10 test builds) | Super 16 2.35:1 Crop (clips from earlier builds) |

All other formats use readout sizes that MLV App already has maps for
(download them from MLV App's Focus Pixel Map menu).

## Installing

Drag the `.fpm` files onto the MLV App window; it installs them next to the program.
Or copy them into the folder that holds the MLV App program:

- Windows: the folder with `MLVApp.exe`
- macOS: right-click MLV App, Show Package Contents, then `Contents/MacOS`
- Linux: the folder with the MLV App executable

Restart MLV App and reopen the clip; the map is then listed under
Installed Focus Pixel Maps.

## How they were made

The EOS M's focus pixel pattern is the same in every 1x3 readout and in every
1:1 readout (MLV App's own maps for all of them line up exactly). The Narrow
readouts keep the rows of the readout they are cut from (1x3 2.35:1 Highest and
1:1 1280p), so each map is that readout's map limited to the narrower width.
The Small and Medium readouts (V10) start 240 (8mm, 1/4") or 120 (1/3", Super 8)
rows and 248 (Small) or 0 (Medium) columns further in than 1280p: whole repeats of the pattern (60 rows, 8 columns), so 1280p's map cut
to its size fits it too.  (An earlier V10 test build read 1104x784, map
1176x813; that size is gone.)

The Large readout (V10) starts on 1620p's columns and Narrow's first row; its map
is the EOS M pattern (repeating every 8 columns and 60 rows, as in every map
above) laid out at that size.

The Wide readout (V10) starts on 1440p's columns and 2.8K's first row; its map is
the same pattern laid out at that size, as Large's.

The Tall readout (V10) is 2.8K's (same first column and row) read 1308 rows deep;
its map is the same pattern laid out at that size.

The 1x3 Short readout (V10) is 1x3 Narrow starting 120 rows lower (two repeats of
the pattern) and 1880 rows tall, so 1x3 Narrow's map cut to its size fits it.
