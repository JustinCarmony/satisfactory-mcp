# Satisfactory MCP

An in-game MCP server for Satisfactory (SML mod). Control building and production in a single-player world over HTTP JSON-RPC. Paid construction uses the game's holograms. The server binds to loopback.

## Tool groups

| Group | Tools |
|---|---|
| Recon | `get_game_info`, `get_player_state`, `get_buildables_summary`, `find_buildables`, `get_machine_status`, `get_ground_z`, `power_check`, `get_resource_nodes`, `list_recipes`, `list_storages`, `get_pipe_status`, `get_water_sites` |
| Building | `build`, `build_many`, `build_belt`, `build_pipe`, `wire`, `dismantle`, `spawn_buildable`, `construct_test`, `move_buildable`, `lightweight_list`, `lightweight_convert`, `lightweight_remove` |
| Manual work | `hand_mine`, `hand_craft`, `gather`, `initialize_starting_inventory`, `teleport_player` |
| Factory operation | `set_recipe`, `configure_machine`, `reset_power_fuse`, `transfer_items`, `transfer_machine_item`, `get_player_inventory`, `give_item` |
| Progression | `get_progression`, `list_schematics`, `select_milestone`, `submit_milestone`, `get_space_elevator`, `submit_space_elevator`, `get_mam_status`, `start_mam_research`, `claim_mam_research`, `unlock_schematic`, `unlock_mam_tree`, `set_phase` |
| Commerce | `get_sink_status`, `claim_sink_coupons`, `buy_sink_schematic`, `get_depot_status`, `withdraw_depot` |
| Session and views | `new_game`, `save_game`, `list_saves`, `load_game`, `quit_game`, `screenshot`, `capture_view` |
| Railroad | `list_trains`, `set_train_timetable`, `set_train_self_driving` |

### Manual work and onboarding

- `new_game(session_name, starting_location?, skip_onboarding: false)` starts with the native drop-pod sequence. The vanilla game map supplies node purity. `gather(kind: "survey")` reports nearby targets, including the starting pod. Dismantle the pod for its native Iron Ore refund. Mine any balance of the HUB recipe cost, then build `Build_Hub_C` and pay the six Tier 0 upgrades. [Official Satisfactory Wiki](https://satisfactory.wiki.gg/wiki/Drop-pod)
- `hand_mine(x, y, z, cycles?, action?)` targets a nearby node or deposit and extracts into the pioneer inventory. A cycle uses the live resource miner's `mMiningCycleDuration` and the node's native extraction yield. Vanilla yields per cycle are 1 Impure, 2 Normal, 3 Pure, and up to 6 from a deposit. [Official Satisfactory Wiki](https://satisfactory.wiki.gg/wiki/Resource_Node)
- `hand_craft(x, y, z, recipe, cycles?, action?)` crafts from the pioneer inventory at a reachable Crafting Bench or Equipment Workshop. Use an exact recipe display name or class. The mod uses the unlocked producer list, manual recipe duration, bench speed, and the game's input and output checks. Live checks measured 0.75 seconds for Iron Ingot, 0.25 seconds for Iron Rod, and 2.5 seconds for Portable Miner at an Equipment Workshop. [Official Satisfactory Wiki](https://satisfactory.wiki.gg/wiki/Crafting_Bench)
- Both tools accept `action: "start"` (default), `"status"`, or `"cancel"`. A start accepts 1–1,000 cycles and the other actions take no target. One job runs at a time. Timers use game time, give no credit before the first cycle, and wait while the pioneer is out of reach or the bench is occupied.
- `gather(x, y, z, kind?, charge_from?)` uses nearby world targets. Kinds are `pickup` (default, including slugs and crash-site debris loot), `foliage`, `crash_site` (opens a pod and moves its loot), and `survey` (no coordinates needed). The survey reports nearby workbench component coordinates and which ones are reachable. Item costs to open crash pods come from the selected wallet. Native power requirements still apply.
- `initialize_starting_inventory()` creates a nearby crate with 100 Iron Ore, 50 Copper Ore, 50 Limestone, 100 Leaves, and 25 Wood. The reply lists the contents and crate coordinates. The grant flag lives in the save and appears as `startingInventoryUsed` in `get_game_info`. The optional kit counts as a cheat. The same tool reports `modBuildTime` from the loaded binary to help confirm which build the game is running.

### Payment, refunds, and transfers

`build`, `build_many`, `build_belt`, `build_pipe`, `wire`, `submit_milestone`,
`submit_space_elevator`, `start_mam_research`, and `buy_sink_schematic` accept
`charge_from`. `dismantle` uses the same choices through `refund_to`.

| Value | Inventory |
|---|---|
| `player` | The pioneer inventory. Default for paid actions other than `wire`. |
| `storage` | Container near `storage_x/y/z`, within `storage_radius_m` (default 3 m). |
| `depot` | The unlocked Dimensional Depot. |
| `none` | Legacy free `wire` only. It is marked as a cheat and remains the default for that tool. |

Construction uses world coordinates in meters, with no requirement to aim the
player camera. Native placement, connection, and availability checks still
apply. Hologram costs include children, length-dependent parts and material
costs. In `build_many`, the top-level wallet must cover the whole batch before
the first build. Each placement then reports its own result. `dry_run: true`
checks placement and affordability.

`transfer_items(from, to, item, count?)` accepts endpoints with
`x/y/z`, `slot`, and optional `radius_m`. Move storage or crate items to storage,
factory input, or generator fuel, and move factory output to storage. The reply
reports how many items fit and both remaining counts.

`list_recipes` returns `craftDurationSeconds`, `producers` with class and
machine `basePowerMW`, `alternate`, and `unlocked` for non-buildable recipes.
Recipe duration is the nominal machine production cycle at 100% clock speed.

### Cheat discovery

`tools/list` reports unconditional cheats as
`_meta["satisfactory-mcp/cheat"]: true` and prefixes their descriptions with
`[CHEAT]`. `_meta["satisfactory-mcp/cheatArguments"]` maps conditional cheat
arguments to the cheat value (`equals`) and the value used when omitted
(`default`). For example, paid wiring explicitly supplies
`charge_from: "player"`, `"storage"`, or `"depot"`.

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
