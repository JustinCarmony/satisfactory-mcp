# Satisfactory MCP

An in-game MCP server for Satisfactory (SML mod): control building and production from any MCP client (Claude, Hermes, your own script) over HTTP JSON-RPC. All construction goes **through the native hologram pipeline** — the game itself validates placement (clearance, foundations, cost) and builds exactly like a player would.

> Single-player Creative/sandbox only. This is an automation tool, not a multiplayer cheat: the server binds to `127.0.0.1` exclusively.

## Capabilities (29 tools)

| Group | Tools |
|---|---|
| Recon | `get_game_info`, `get_player_state`, `get_buildables_summary`, `find_buildables`, `get_machine_status` (+ connector and power-socket coordinates), `get_ground_z`, `power_check` (+ sockets), `get_resource_nodes`, `list_recipes`, `list_storages` |
| Building | `build` (`grid` — world-grid snapping, `flat_z` — level floors, `dry_run` — validate without building), `build_many` (batch in one call), `build_belt` (native `straight`/`curve` build modes, `via` waypoints, `dry_run`), `wire`, `spawn_buildable`, `move_buildable` |
| Lightweight buildables | `lightweight_list`, `lightweight_remove`, `lightweight_convert` — foundations and walls are stored as lightweight instances that plain actor APIs do not see |
| Gameplay | `dismantle`, `set_recipe`, `give_item`, `teleport_player`, `set_phase` |

### Power line payment

`wire` takes two connector positions (`x1/y1/z1` and `x2/y2/z2`) and
optional search radii `r1/r2`, all in meters. Use `charge_from` to choose
how to pay for the line.

| `charge_from` | Payment |
|---|---|
| `"none"` or omitted | Free connection |
| `"player"` | Power Line recipe ingredients from the player inventory |
| `"storage"` | Power Line recipe ingredients from the closest storage container to `storage_x/y/z` within `storage_radius_m` (default 3 m) |

A paid request requires the full recipe cost in the selected inventory before
building. An unavailable inventory or insufficient items returns an error.
Successful calls report `chargedFrom` and `charged`, and storage payments
also report the resolved `storageAt`. If both connectors already share a
circuit, the response reports `alreadyConnected: true` and an empty charge.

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
