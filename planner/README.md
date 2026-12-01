# PAP Planner

PC program for the pick & place. It turns a board's Gerber, BOM and pick & place files into a `.pap` job,
uploads the job to the Pi and shows the machine while the job runs.

Start: double-click `planner.cmd` (or `node server.js`), then open http://localhost:8780.
Node 18 or newer, no npm packages. Tests: `npm test`.

## Tabs

| Tab | What it does |
|---|---|
| Board | Designs (one per board design), file drop, parts list, board view, boards on the bed, part numbers, .pap and upload |
| Machine | Top and bottom camera, status, job controls, the running job's lines with the current line marked, console |
| Feeders | The machine's feeders: edit, add, delete, pockets, test buttons, auto detect; part numbers of the project without a feeder |
| Settings | Pi address and website password, job defaults, the prepare / park functions |

## Workflow

1. **+ Project** (one project = one job).
2. **+ Design**, then drop the files on the drop area or the board view: the Gerber zip (or single files),
   the BOM and the PnP file. KiCad and JLC/EasyEDA exports are recognised; layers and columns can be
   changed under *Files and layers* and *BOM / PnP columns*.
3. Click parts on the board view (or tick them in the list) to switch them on or off. Shift + drag switches
   all parts in an area. Parts without a part number, without pads, with an unexpected pad count or on the
   bottom side start switched off and show ⚠.
4. *Paste pads of disabled parts*: the pads of parts that are switched off (and pads that belong to no part)
   still get paste.
5. **Boards on the bed**: one entry per board the job places, with its design, the machine X / Y of its lower
   left corner and how it is found:
   - *fiducials*: choose 2 or 3 of the green circles on the board view; the top camera measures them;
   - *corner photos*: the job waits until the corners are photographed on the Pi display;
   - *none*: the board lies exactly at X / Y.
6. **Part numbers**: rotation correction (tape orientation vs. CAD) and nozzle per part number. Saved for all
   projects.
7. **Show .pap**, **Upload to Pi** or **Upload & run**. The upload goes to `/jobs/<project>.pap` and the Pi
   checks it at once (missing feeders, errors with line numbers).

## How the job is built

- Feeders are found by part number: `[feeders]` lists the part numbers, and each part's `feeder =` is its
  part number. A feeder on the machine must have that part number.
- Board coordinates start at the lower left corner of the board outline. The PnP file may use the Gerber
  origin or the board corner; the planner takes the one that fits the pads.
- One paste dot per pad (pad centre). The amount scales with the pad area (Settings: amount for a
  reference pad of 0.6 mm²).
- Each board gets a function `board_<n>` (`ORIGIN`, then `FIDUCIALS` or `LOCATE_BOARD`, then paste dots that
  don't fit a `paste =` line: parts with many pads, disabled parts). It runs before the board's first part.
- With several boards, part names get the board number: `R1/2` is R1 on board 2.
- At most 30 boards per job (32 functions on the machine).

## Files

| Path | Content |
|---|---|
| `server.js` | local server: storage, .pap, link to pap-web |
| `lib/gerber.js` | Gerber RS-274X reader |
| `lib/table.js` | BOM / PnP reader with column detection |
| `lib/zip.js` | zip reader |
| `lib/design.js` | pads to parts, checks, fiducial candidates |
| `lib/pap.js` | .pap writer |
| `lib/pilink.js` | pap-web login, WebSocket, upload, camera |
| `public/` | the page |
| `data/` | settings and projects (not in git) |

The Pi side: protocol `JOB ... line=` (the line being run) and the job commands `ORIGIN` and `FIDUCIALS`
([pap-format.md](../../pap-format.md), [protocol.md](../../protocol.md)).
