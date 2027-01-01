# Satisfactory MCP

An in-game MCP server for Satisfactory (SML mod). Control building and production in a single-player world over HTTP JSON-RPC. Paid construction uses the game's holograms. The server binds to loopback.

## Tool groups

| Group | Tools |
|---|---|
| Recon | `get_game_info`, `get_player_state`, `get_buildables_summary`, `find_buildables`, `get_machine_status`, `get_ground_z`, `power_check`, `get_resource_nodes`, `list_recipes`, `list_storages`, `get_pipe_status`, `get_water_sites` |
| Building | `build`, `build_many`, `build_belt`, `build_pipe`, `wire`, `dismantle`, `spawn_buildable`, `construct_test`, `move_buildable`, `lightweight_list`, `lightweight_convert`, `lightweight_remove` |
| Worker bodies | `spawn_worker`, `list_workers`, `worker_move`, `set_worker_status`, `despawn_worker`, `worker_queue`, `teleport_player_to_worker`, `open_worker_menu` |
| Foreman | `factory_overview`, `gather_area`, `refuel_generators`, `build_row` |
| Blueprints | `blueprint_capture`, `blueprint_list`, `blueprint_get`, `blueprint_preview`, `blueprint_place` |
| Manual work | `hand_mine`, `hand_craft`, `gather`, `initialize_starting_inventory`, `teleport_player` |
| Factory operation | `set_recipe`, `configure_machine`, `reset_power_fuse`, `transfer_items`, `transfer_machine_item`, `get_player_inventory`, `give_item` |
| Progression | `get_progression`, `list_schematics`, `select_milestone`, `submit_milestone`, `get_space_elevator`, `submit_space_elevator`, `get_mam_status`, `start_mam_research`, `claim_mam_research`, `list_hard_drives`, `claim_hard_drive`, `rescan_hard_drive`, `unlock_schematic`, `unlock_mam_tree`, `set_phase` |
| Commerce | `get_sink_status`, `claim_sink_coupons`, `buy_sink_schematic`, `get_depot_status`, `withdraw_depot` |
| Session and views | `new_game`, `save_game`, `list_saves`, `load_game`, `quit_game`, `creature_hostility`, `screenshot`, `capture_view`, `set_spectator_camera`, `follow_camera`, `orbit_camera`, `release_camera`, `get_camera_state` |
| Railroad | `list_trains`, `set_train_timetable`, `set_train_self_driving` |

### Manual work and onboarding

- `new_game(session_name, starting_location?, skip_onboarding: false)` starts with the native drop-pod sequence. The vanilla game map supplies node purity. `gather(kind: "survey")` reports nearby targets, including the starting pod. Dismantle the pod for its native Iron Ore refund. Mine any balance of the HUB recipe cost, then build `Build_Hub_C` and pay the six Tier 0 upgrades. [Official Satisfactory Wiki](https://satisfactory.wiki.gg/wiki/Drop-pod)
- `hand_mine(x, y, z, cycles?, action?, worker?)` targets a nearby node or deposit and extracts into the active body’s inventory. A cycle uses the live resource miner's `mMiningCycleDuration` and the node's native extraction yield. Vanilla yields per cycle are 1 Impure, 2 Normal, 3 Pure, and up to 6 from a deposit. [Official Satisfactory Wiki](https://satisfactory.wiki.gg/wiki/Resource_Node)
- `hand_craft(x, y, z, recipe, cycles?, action?, worker?)` crafts from the active body’s inventory at a reachable Crafting Bench or Equipment Workshop. Use an exact recipe display name or class. The mod uses the unlocked producer list, manual recipe duration, bench speed, and the game's input and output checks. Live checks measured 0.75 seconds for Iron Ingot, 0.25 seconds for Iron Rod, and 2.5 seconds for Portable Miner at an Equipment Workshop. [Official Satisfactory Wiki](https://satisfactory.wiki.gg/wiki/Crafting_Bench)
- Both tools accept `action: "start"` (default), `"status"`, or `"cancel"`. A start accepts 1–1,000 cycles and the other actions take no target. Each body runs one job at a time. Two crafting jobs require distinct benches. Timers use game time, give no credit before the first cycle, and wait while the body is out of reach or the bench is occupied.
- `gather(x, y, z, kind?, charge_from?, worker?, action?)` uses nearby world targets. Kinds are `pickup` (default, including slugs and crash-site debris loot), `foliage`, `crash_site` (opens a pod through the native open-pod path and moves its loot), `crash_debris` (dismantles crash-site wreck debris within 25 m with native refunds), and `survey` (no coordinates needed). The survey reports nearby workbench component coordinates, crash sites (cost type/requirements), and dismantlable crash debris. Item costs to open crash pods come from the selected wallet (including `worker` and `storage` without touching the pioneer inventory). Native power requirements still apply (`wire` can connect to power-gated drop pods). `dismantle` also supports crash-site wreck debris and opened, looted drop pods (`AFGCrashSiteBaseActor`), enforcing the same 25 m body reach (worker when given, else pioneer). Use `action: "status"` or `"cancel"` for a timed worker pickup.
- Hard drives: after `start_mam_research` and `claim_mam_research` finish a 600 s hard-drive scan, call `list_hard_drives()` to see each unclaimed drive's `index`, native `hardDriveId` (when exposed), reroll state, and offered alternates; `claim_hard_drive(schematic, hard_drive_id?|index?)` to claim an offered alternate through the native MAM UI path (rejecting unoffered recipes); and `rescan_hard_drive(hard_drive_id?|index?)` to trigger the vanilla one-rescan-per-drive reroll.
- Creature hostility & world transitions: `creature_hostility(mode?)` reads or sets `FG.PlayerRules.CreatureHostilityMode` (`"default"`, `"passive"`, or `"retaliate"`) strictly in the user's `GameUserSettings` (persists across restarts and applies to every save; never touches Advanced Game Settings or creative mode), and `new_game` accepts `creature_hostility`. `get_game_info` reports `advancedGameSettingsEnabled` (`null` when unavailable) and `worldTransitionInProgress`. `load_game` and `new_game` drain briefly for in-flight world calls (refusing with `world_calls_in_flight` if any remain), accept `wait: true` (and `wait_timeout_s`) to wait until the new world has an active pawn, reject world-touching tools during a transition with `world_transition_in_progress`, and auto-expire stuck transition/loading/teardown flags after 120 s so recovery tools (`get_game_info`, `list_saves`, `load_game`, `new_game`, `quit_game`) remain usable.
- AWESOME Shop & recipes: `buy_sink_schematic` accepts `count` (1–100) for repeatable part bundles and refuses purchases before spending coupons if the 30-slot `shopInventory` would overflow (`shop_inventory_full`). `build`, `build_many`, and `hand_craft` rank exact class > exact display name > partial match and prefer unlocked standard recipes within the same tier (naming locked recipes on error). Blueprint capture errors instead of silently truncating past 256 pieces / 512 links (repeat up to 32 copies / 1024 pieces), and `blueprint_preview` validates each piece's full rotated footprint coverage over blueprint foundations.
- `initialize_starting_inventory()` creates a nearby crate with 100 Iron Ore, 50 Copper Ore, 50 Limestone, 100 Leaves, and 25 Wood. The reply lists the contents and crate coordinates. The grant flag lives in the save and appears as `startingInventoryUsed` in `get_game_info`. The optional kit counts as a cheat. The same tool reports `modBuildTime` from the loaded binary to help confirm which build the game is running.

### Spectator camera

Use `set_spectator_camera(pos, look_at | rotation, fov?, lerp_s?)` for a fixed shot
or `follow_camera(target, offset?, fov?, lerp_s?)` for a moving subject. Positions,
look-at points, and offsets use `{x,y,z}` in world-space meters. Explicit rotation
uses `{pitch,yaw,roll?}` in degrees. A follow target can be a worker's name or the
exact object name or path of a loaded actor. The default follow offset is
`{x:-8,y:-6,z:4}`. Shots ease in over three seconds by default. Pass `lerp_s: 0`
for a cut. The camera loads terrain around itself, so a shot far from the
pioneer still renders fully after a moment.

`orbit_camera(center, radius_m, height_m?, deg_per_s?, start_deg?, fov?, lerp_s?)`
circles a point until released, always looking at it. `height_m` is the camera
height above the center and defaults to half the radius. `deg_per_s` defaults
to 4 and may be negative. Without `start_deg` the orbit continues from the
camera's current bearing, so a repeated call changes the subject or speed
without a jump.

Every shot tool also accepts `hide_hud`, `protect_player`, and `owner`.
`hide_hud: true` hides the game HUD and `protect_player: true` makes the
pioneer undamageable (listed as a cheat argument in `tools/list`). Both end the moment the shot ends, whether by release,
local input, or travel. `owner` is a label of up to 32 characters that
`get_camera_state()` returns with `hudHidden` and `playerProtected`, so a
caller can tell who holds the viewport.

The tools take the local viewport after 120 seconds of idle time by default.
Set `IdleSeconds` (1–3600) under `[SatisfactoryMCP.SpectatorCamera]` in the
game's `Saved/Config/Windows/Game.ini` and restart to adjust the interval.
Local input restores the normal view immediately and sets `yielded: true` in
`get_camera_state()`. A new request is required after a yield or idle refusal.
`release_camera()` returns the viewport to the pioneer. Travel and shutdown
discard the camera. The pioneer stays in place, and the camera is excluded from
saves. `screenshot` captures the live view and `capture_view` renders off-screen.

### Worker bodies

Workers are single-player stand-ins. Each has the pioneer’s third-person mesh,
an overhead name and task label, a map and compass marker, and an empty
24-slot inventory. Hostile creatures ignore workers. The save keeps each
worker’s name, position, inventory, custom status, marker icon, and color slot. Each worker streams nearby world cells so it can work away from the pioneer. After a long jump, poll `areaReady` before interacting with local targets. Reloaded workers start
idle.

| Tool | Arguments and behavior |
|---|---|
| `spawn_worker` | `name, x?, y?, z?, icon?`. Creates a worker if the current Project Assembly phase has room. The default icon is `person`. Supply all three coordinates in meters at capsule-center height, or omit them to spawn on ground near the pioneer. Names are case-insensitive. |
| `list_workers` | Returns positions, inventories, statuses, tasks, marker icon names, marker colors as `#RRGGBB`, and whether the mesh and map marker are active. Also returns the zero-based Project Assembly `phase`, current `limit`, and `nextLimit`. |
| `worker_move` | `worker, x?, y?, z?, mode?, action?`. Use `action: "start"` with all three coordinates, then `"status"` or `"cancel"` with just `worker`. Reports `state`, `travelSeconds`, and `runSpeedMps`. The default `walk` follows the ground in a straight line at the pioneer's configured sprint speed. `jump` relocates instantly to the exact capsule-center coordinates. |
| `set_worker_status` | `worker, text?, icon?`. Supply text, icon, or both. Text is a single line of up to 80 characters. The active job supplies its own label until it ends. |
| `despawn_worker` | `name, storage_x, storage_y, storage_z, storage_radius_m?`. Removes an idle worker after its entire inventory fits in the selected storage container. |
| `teleport_player_to_worker` | `name`. Teleports the human pioneer to a safe ground spot at least 3 m from the named live worker (or beside the HUB when `name` is `"HUB"`), facing the target. Uses the same code path as the in-game menu and never moves or alters workers. |
| `open_worker_menu` | `open?` (default `true`). Opens, refreshes, or closes the in-game `J` worker teleport menu and returns the live destination list. |

#### In-game worker teleport menu (`J`)

While playing in a loaded world, press **`J`** (unbound in vanilla Satisfactory; `F8` also works as a secondary alias) to open the **Worker Teleport** overlay menu:

- Lists the **HUB** (when built) and every live worker with its name, colored job icon and role tag, active task or status text, and distance from the pioneer.
- Refreshes automatically on open (and via the **Refresh** button) to reflect workers spawned or removed since the last open.
- Clicking any destination teleports only the human pioneer to a clear ground spot at least 3 m from the worker (or beside the HUB), facing the target, and closes the menu. Workers continue running uninterrupted.
- Press **`J`**, **`F8`**, **`Esc`**, click **Close**, or click outside the dialog to close the menu and return mouse and keyboard control to the game. Hotkeys are ignored while typing in a text input, when the mouse cursor is active, or when any other Satisfactory menu/pause screen is open.

Worker capacity is five at Project Assembly phase index 0 (Onboarding), then
grows by two per unlocked phase. For example, Distribution Platform (index 1)
allows seven workers and Construction Dock (index 2) allows nine. The limit
uses the current index reported by `get_progression`. If capacity falls
below the current headcount, existing workers stay and spawns are blocked.
When the phase is unavailable, `list_workers` reports `phase: -1` and uses
the starting limit.

Worker map and compass icons accept `person`, `mining`, `build`, `logistics`,
`gather`, `power`, and `scout`. Each worker keeps the color of its slot
across reloads. The palette contains 19 distinct slot colors and repeats for
higher slots. Workers from older saves start with `person` and receive
slot colors.

Walking stops at walls, steep ground, or gaps. It has no pathfinding, climbing,
swimming, or door interaction. Use waypoints at capsule-center height or `mode: "jump"` for those
routes. Supply `worker: "name"` to `hand_mine`, `hand_craft`, and `gather`
to use that worker’s own reach and inventory. Omit `worker` to operate the
pioneer.

### Worker queues and batch tools

`worker_queue(worker, jobs, mode?, repeat?)` runs a save-persistent sequence
in game time. The default mode is `append`. `replace` cancels the active queue
job and discards the pending jobs. `repeat` is the number of full passes
(default 1) or `"forever"`. An error pauses that queue and leaves its
remaining jobs visible through `list_workers` as `currentJob`,
`queueLength`, `queuePaused`, and `lastError`. Use an empty append to retry
after fixing the reason, or an empty replacement to clear the queue.

Each job has a `type` and the following fields. Positions are in meters.

| Type | Fields |
|---|---|
| `move` | `x, y, z, mode?` with `walk` or `jump`. |
| `mine` | `x, y, z, until` with `{"count":N}` for newly mined units or `{"inventory":N}` for the current inventory total. A final native mining cycle can bring in more than the exact target. The same `until` works directly on `hand_mine`. |
| `craft` | `x, y, z, recipe, count` where count is recipe cycles. |
| `gather` | `x, y, z, radius_m?, kinds?`. Sweeps only targets in the worker’s native reach. Add move jobs to harvest farther around an area. |
| `deposit`, `withdraw` | `endpoint, item, count`. Use a `transfer_items` endpoint and a number or `"all"` for that item. |
| `refuel` | `x, y, z, radius_m?, item?, count?`. Uses the worker by default and accepts the usual wallet options. |
| `wait` | `seconds` in game time, up to one day. |

`gather_area(x, y, z, radius_m?, kinds?, worker?, action?, charge_from?)`
starts the same sweep directly. Poll or cancel using the same body. Default
kinds are `pickup` and `foliage`; include `crash_site` explicitly to attempt
opening pods and pay their costs. Native reach and collection times apply
to every target.

Include `chainsaw` for reachable trees and shrubs, including plants whose base
is under a platform but whose trunk or canopy can be reached. The named worker
must carry a crafted Chainsaw and pays one Solid Biofuel per completed cut.
The sweep reports `foliageCut` and collects the fallen foliage's resource drops.

`refuel_generators(x, y, z, radius_m?, item?, count?, charge_from?, worker?)`
tops up each compatible generator item inventory to the requested count
(default 100), closest first. Use a player, worker, or storage wallet.
Omit `item` to pick a compatible item from that wallet.

`build_row(query, x, y, z, count, spacing_m, direction_deg?, yaw?, recipe?,
belt?, power?, power_offset_m?, charge_from?, worker?)` places evenly
spaced structures. `belt` names a conveyor recipe and connects free
neighboring ports where the hologram can place a link. `power: true`
places and wires a parallel row of Mk.1 poles. The aggregate check reserves
a conservative upper allowance for links before placement. Each finished
part debits its own native cost, and each failed placement or link reports
its reason. Connect the poles to a power source separately.

`factory_overview(near?, radius_m?)` reports production groups, factory
recipes, nominal rates at the current clock and boost, measured rates
estimated from native productivity, standby and input starvation, circuit
capacity and draw, generator fuel and runtime at capacity, storage totals,
and HUB, Space Elevator, and MAM progress. Supply `near: {x,y,z}` and
`radius_m` to filter factory data. Progression remains global.

JSON replies are minified by default. Optional empty fields are omitted
and coordinates are rounded to 0.1 m. Pass `verbose: true` to any tool
for all fields and full precision. List fields used as collection results
keep their empty arrays.

### Conveyor lifts

Call `build_belt` with a conveyor lift recipe and coordinates near a free
output port. Set `lift_height_m` to the outlet elevation minus the inlet
elevation in meters. Negative heights place the output below the input.
The target search uses the resolved source port's elevation plus
`lift_height_m` in place of `to_z`. Omit `lift_height_m` to derive the height
from the destination port or, for a loose outlet, from `to_z`. All six
coordinates are still required. Native height, clearance, and snap rules
apply.

This call previews a 12 m drop from a free output at `(-2279, -765, 197)`.

```json
{"query":"Conveyor Lift Mk.6","from_x":-2279,"from_y":-765,"from_z":197,"to_x":-2279,"to_y":-768,"to_z":185,"from_radius_m":0.5,"to_radius_m":0.5,"lift_height_m":-12,"allow_loose_end":true,"dry_run":true}
```

The preview reports signed `liftHeightM` and `liftDirection`. The
`liftPreview` object gives the base and outlet transforms, native height
limits, and step size. A request outside the native height grid reports the
requested height and the nearest grid height.
If the wallet is short, the preview reports `valid: false` and lists the
missing items and quantities in `missingMaterials`. Set `allow_loose_end: true`
to leave the lift outlet free when the search finds no compatible input.

Omit `dry_run` to build. Use the returned `outlet.at` as the next call's
`from_*` to attach a belt or continue the lift at the same X and Y in
the same flow direction.
A lift attached to a factory output can have a horizontal offset from
that factory port.
Floor holes are passthroughs and cannot be targeted by `from_*` or `to_*`
as conveyor ports. A joint that needs a floor-hole snap must be placed
in-game. For a route built entirely with `build_belt`, chain loose outlets
where the game allows the snap or use a belt to reach another lift.

### Hypertubes

Call `build_pipe` with `kind: "hypertube"` and coordinates in meters near
two existing sockets. The search radius defaults to 3 m. Use `from_actor`
and `to_actor` with actor names to narrow endpoint selection when needed.

```json
{"kind":"hypertube","from_x":-636,"from_y":2356,"from_z":-32,"to_x":-643,"to_y":2352,"to_z":-23,"radius_m":4,"charge_from":"player","dry_run":true}
```

The game routes and validates the spline, including its length limit. The
preview reports the selected actors and native cost. A paid build also
returns `id`, `from` and `to`. A support holds the tube at its snap point.
`fromTravelConnected` and `toTravelConnected` report direct links to other
Hypertube parts. When the next segment starts at the same support, it
uses the free tube end at that support.

To snap an entrance to a tube end or support, call `build` with
`query: "Build_PipeHyperStart_C"`, `snap_hypertube: true` and coordinates
near the socket. The build reply includes the entrance's `powerConnector`
coordinates for a subsequent paid `wire` call.

### Payment, refunds, and transfers

`build`, `build_many`, `build_belt`, `build_pipe`, `wire`, `submit_milestone`,
`submit_space_elevator`, `start_mam_research`, and `buy_sink_schematic` accept
`charge_from`. `dismantle` uses the same choices through `refund_to`.

| Value | Inventory |
|---|---|
| `player` | The pioneer inventory. Default for paid actions other than `wire`. |
| `storage` | Container near `storage_x/y/z`, within `storage_radius_m` (default 3 m). |
| `depot` | The unlocked Dimensional Depot. |
| `worker` | Inventory of the named `worker`. The default whenever a worker is supplied. |
| `none` | Legacy free `wire` only. Marked as a cheat and the default for wiring without a worker. |

A named worker can select its own inventory, storage, or Depot. Use
`charge_from: "worker"` or `refund_to: "worker"` together with `worker: "name"`
to make the choice explicit. Calls with a named worker reject the player wallet.

Construction uses world coordinates in meters, with no requirement to aim the
player camera. Native placement, connection, and availability checks still
apply. Hologram costs include children, length-dependent parts and material
costs. In `build_many`, the top-level wallet must cover the whole batch before
the first build. Each placement then reports its own result. `dry_run: true`
checks placement and affordability.

`transfer_items(from, to, item, count?)` accepts endpoints with
`x/y/z`, `slot`, and optional `radius_m`, or a worker endpoint written as
`{"slot":"worker","worker":"name"}`. Move storage, crate, or worker items to
storage, a worker, factory input, or generator fuel. Factory output can go to
storage or a worker. The reply reports how many items fit and the counts in
both inventories. `transfer_machine_item`, `withdraw_depot`, and
`claim_sink_coupons` also accept `worker: "name"`.

`list_recipes` returns `craftDurationSeconds`, `producers` with class and
machine `basePowerMW`, `alternate`, and `unlocked` for non-buildable recipes.
Recipe duration is the nominal machine production cycle at 100% clock speed.

### Cheat discovery

`tools/list` reports unconditional cheats as
`_meta["satisfactory-mcp/cheat"]: true` and prefixes their descriptions with
`[CHEAT]`. `_meta["satisfactory-mcp/cheatArguments"]` maps conditional cheat
arguments to the cheat value (`equals`) and the value used when omitted
(`default`). For example, paid wiring explicitly supplies
`charge_from: "player"`, `"storage"`, `"depot"`, or `"worker"`. For tools
with conditional defaults, `defaultWhenPresent` maps a companion argument to
the default used when that argument is supplied.

### Live acceptance harness

Run `python3 harness/legit_play.py discovery` to verify tool metadata.
The mutating scenarios require `MCP Loop Test` as the loaded session.
Use `from-zero` to create a fresh Grass Fields world, complete Tier 0 and
report elapsed game time. Use `starter` to verify the exact grant and
refusal after save and reload. `gather` accepts a JSON fixture with a
`kind` and `point`; `wallet` accepts an ordered JSON list of tool arguments
and expected results, and checks that the pioneer inventory stays unchanged.
Use `logistics` with a fixture containing `source`, `destination`, `machine`, and
`fuel_machine` coordinates, input, output, and fuel item names, and an optional
`count`. It checks storage-to-storage, storage-to-input, storage-to-fuel,
and output-to-storage against stocked inventories.

Run `python3 harness/worker_bodies.py bodies --fixture <json>` in `MCP Loop Test`
with two `mining_bodies`, two `nodes`, two `crafting_bodies`, two `benches`,
and a ground-level `walk_target`. It checks concurrent jobs, movement,
pioneer isolation, and save/reload. Use `actions` with an ordered list of
`tool`, `args`, and `expect` entries for additional worker gather, wallet,
transfer, and despawn checks against the resulting workers.

Run `python3 harness/foreman.py queue --fixture <json>` with mining and crafting
body positions, their node and bench, and storage coordinates to verify queued
work, repetition, save/reload, and failure pause. Run `foreman.py compact`
to check response formatting and the factory overview.

### Image brightness

Both image tools default to `brightness: "auto"`. During low daylight,
`capture_view` checks the captured image in either camera mode and renders a
simulated daylight view if the subject is dark. It uses captured material
colors and surface normals with fixed diffuse light. The live viewport and
the saved world's clock are unaffected. Use `brightness: "day"` to always
render this view. It has simplified lighting without the original shadows,
reflections, or translucent effects.

`screenshot` captures the player viewport and only lifts dark nighttime
shadows in the returned pixels. It accepts `"auto"` and `"off"`. Either tool's
`"off"` setting keeps the original lighting or pixels and preserves any
explicit `capture_view` exposure and levels options. Read `brightnessApplied`
in the reply to see whether the tool applied `"day"`, `"shadow_lift"`, or
returned the image with `"off"`.

## Security

- Every `POST /mcp` requires `Authorization: Bearer ***`. The token is read from `Mods/SatisfactoryMCP/mcp.ini` (`token=...`, optional `port=...`) or generated once at first launch into `Mods/SatisfactoryMCP/mcp_token.txt` (stable across restarts).
- Browser drive-by attacks are blocked: no CORS headers at all, foreign `Origin`/`Host` → 403 (DNS-rebinding guard per the MCP spec), non-JSON content type → 415.
- Limits: body ≤ 512 KB, headers ≤ 16 KB, ≤ 8 concurrent connections.
- `/health` stays token-free.

## Client configuration

```json
{
  "mcpServers": {
    "satisfactory": {
      "type": "http",
      "url": "http://127.0.0.1:8898/mcp",
      "headers": { "Authorization": "Bearer <token from mcp_token.txt>" }
    }
  }
}
```

curl:
```bash
curl -s -X POST http://127.0.0.1:8898/mcp \
  -H 'Content-Type: application/json' \
  -H 'Authorization: Bearer ***' \
  -d '{"jsonrpc":"2.0","id":1,"method":"tools/list"}'
```

## Building

Requires the [Satisfactory Modding Starter Project](https://docs.ficsit.app/) (v3.12+) and Unreal Engine 5 with the CSS profile.

```bash
# from the StarterProject root
RunUAT.bat -ScriptsForProject=FactoryGame.uproject PackagePlugin \
  -project=FactoryGame.uproject -clientconfig=Shipping -DLCName=SatisfactoryMCP \
  -build -platform=Win64 -nocompileeditor
```

Copy `Mods/SatisfactoryMCP/Binaries/Win64/*.dll` into `<game>/FactoryGame/Mods/SatisfactoryMCP/Binaries/Win64/`.

## Layout

```
Source/SatisfactoryMCP/
  Private/McpHttpServer.cpp   — HTTP server (raw socket, bearer auth, limits)
  Private/McpRpc.cpp          — JSON-RPC 2.0 layer (initialize, tools/list, tools/call)
  Private/McpTools.cpp        — all tools: hologram pipeline, lightweight subsystem, power
  Private/SatisfactoryMCPModule.cpp — starts the server at game startup
```

## Factory First campaign

`harness/factory_first_capabilities.yaml` tracks the production and
progression dependencies. The Python harness uses a separate journal checkout
for saves, verified receipts, and live viewport screenshots.

```bash
python3 harness/factory_first.py --journal-dir PATH --status
python3 harness/factory_first.py --journal-dir PATH --next
```

`--status` reads the graph and journal offline. `--next` runs up to one
implemented, dependency-ready step in the loaded `MCP Factory First` world.
Use the same host and OS user for each run. The runner serializes game access,
checks for changes to the active world and player pose, and saves a recovery
checkpoint before each scheduled step. Stand still while a step runs and use
the pause file or scheduler control before taking over. Pose checks detect
movement or turns reported by the game.

Publish the journal receipt before handing off to a new checkout. Until the
receipt is present, the local attempt holds subsequent runs. If a run stops
partway, `--status` identifies the attempt and recovery save, and the attempt
lists each game change it requested. Inspect the journal and game, then
reconcile or restore the campaign before releasing the hold with
`--acknowledge-interruption NODE`. When the Iron Viaduct borrows Wire, it puts
the Copper Pavilion's Cable Constructor on standby so Wire collects in the
upstream buffer. A `pavilion-standby.json` marker in the state directory lets
a resumed run restart Cable production. A standby with no marker stops the run
before it changes anything. To pause unattended game changes,
create `satisfactory-factory-first/pause` under `$XDG_STATE_HOME` or
`~/.local/state`. Remove that file when ready to resume.

## License

MIT — see [LICENSE](LICENSE).
