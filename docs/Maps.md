# Maps

Maps (Start menu > Maps) shows maps that are kept on this computer, so that they work without a network: for a trip, a boat, a power cut. The
idea and the list of maps come from [Project N.O.M.A.D.](https://github.com/Crosstalk-Solutions/project-nomad), which serves the same files from
a home server; here the program is part of the system and reads, draws and searches them itself (`src/Maps`, `src/Gui/Controls/MapView`,
`src/Desktop/MapsWindow`). The maps are made of the data of [OpenStreetMap](https://www.openstreetmap.org/copyright) by
[Protomaps](https://protomaps.com/), in the [PMTiles](https://github.com/protomaps/PMTiles) format. The names of both are shown on the map.

## Using it

**Offline Maps** lists what is here and what there is to get:

- *World overview* (about 45 MB): countries, cities and the main roads of the whole world, what is around everything else. Get this first.
- The maps of N.O.M.A.D.'s list: the states of the USA, in all detail. *Refresh List* fetches the list of today; a map of which there is a newer
  version says so, and *Download* then puts the new one in its place.
- *Visible Area...* (Ctrl+D): whatever the map shows at the moment, anywhere in the world, cut out of the newest map of the whole world
  (more than 100 GB, of which only the parts for the area are fetched). The dialog says how large each degree of detail is.
- *Import File...* (Ctrl+O), or a file dropped on the window: a `.pmtiles` file of your own.

A download can be stopped, goes on where it was (also after the computer was off), and several wait for one another. The network is used for
nothing else: not for looking at a map, nor for a search.

**Map**: drag it, or use the arrow keys and Page Up and Page Down; the wheel, a double click, + and - zoom, Home shows everything there is.
*Find* (Ctrl+F) looks for towns, regions and countries on all maps, for streets, shops and other places near what the map shows (by name, or by
what they are: "pharmacy"), and understands positions ("21.3 N, 157.86 W" or "21.3, -157.86"). Accents and apostrophes do not matter. The
context menu puts a pin at a place and copies its position.

## Where things are

| | |
| --- | --- |
| `/AppStore/Maps/<map>.pmtiles`, `.json` | a map and what it is (`MapRecord`). A `.pmtiles` file put there by hand is shown too |
| `/AppStore/Maps/<map>.part` | a download that is not finished |
| `/AppStore/Maps/catalog.json`, `settings.json` | the list of maps as it was last fetched, and where the map was looked at |

Servers: `raw.githubusercontent.com` and `github.com` (the list, the maps and their checksums), `build-metadata.protomaps.dev` and
`build.protomaps.com` (the map of the world). Requests say `TheoryCraftOS-Maps/1.0` and nothing about the user; what is asked of the last one does
tell it which area is wanted.

## How it works

| Part | What it does |
| --- | --- |
| `TileMath` | positions, the Mercator square, and the number of a tile along the Hilbert curve |
| `MapArchive` | PMTiles version 3: the header, directories with leaves, gzip and zstd. Reads a tile with one or two reads of the file |
| `VectorTile` | Mapbox Vector Tiles: layers, features, properties; the geometry is unpacked only to be drawn |
| `MapSet` | several maps as one: the most detailed one at a place answers, and where none has a tile the larger one around it is enlarged |
| `Coverage`, `MapStyle`, `MapText`, `MapPainter` | anti-aliased shapes and lines, colours and widths for each zoom, names with halos (also along streets) that do not cover one another |
| `PlaceSearch` | the index of places of each map (made at the first search), and the search around a place |
| `MapExtract` | the plan of an area: which parts of the file on the server to ask for, and the new file's directory. Its size is known before it begins |
| `MapDownload`, `MapStore`, `MapCatalog` | downloads that go on, SHA-256 checksums (the ones of the repository's large file storage), the folder, the list |
| `MapService` | all of it on threads that exist only while there is something to do (`maps-download`, `maps-search`) |
| `gui::MapView` | the control: paints on a thread (`map-paint`) at the screen's resolution, and shows the last picture moved and stretched meanwhile |

A tile is painted once for a zoom and kept, so moving the map only places the names anew. A map that is deleted is let go by the view first; the
file goes when nobody reads it any more.

Everything that comes from a file or a server is checked: ranges, counts, zooms, sizes after unpacking, names that become file names.

## Limits

- Maps compressed with Brotli cannot be opened (the system has no decoder for it), nor ones made of AVIF pictures or MapLibre tiles. PNG, JPEG
  and WebP tiles are drawn.
- There are no directions from one place to another, and one pin, which is not kept.
- Streets, shops and the like are found within ten to twenty kilometres of what the map shows; towns everywhere.
- On a FAT32 disk a map can be at most 4 GB. The window says so before the download begins.

## Tests

- `tests/run_host_tests.sh MapsTest MapsThreadTest UiGuideTest`: tile numbers, files with and without leaves and compression, cut short and with
  flipped bits; every way a download can stop and go on, against a pretended server; areas compared tile by tile; names; the search; painting at
  every zoom; threads that paint, search and delete at once (with ThreadSanitizer); the window from the keyboard.
- `tests/maps_qemu.sh [map]`: the kernel fetches the overview, a map (Hawaii) and a small area (Vaduz) from the real servers, shows and searches
  them, and deletes the area while it is on the screen. The picture goes to `build/maps-qemu/maps.png`.
