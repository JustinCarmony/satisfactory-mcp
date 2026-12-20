#!/usr/bin/env python3
"""Repeatable Satisfactory MCP full-playthrough verification harness (stdlib only)."""

from __future__ import annotations

import argparse
import base64
import json
import math
import pathlib
import re
import sys
import tempfile
import time
import urllib.error
import urllib.request
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent
CAPABILITIES_PATH = ROOT / "capabilities.yaml"
GAME_DATA_PATH = ROOT / "game_data.json"
EVIDENCE_DIR = ROOT / "evidence"
DEFAULT_MCP_URL = "http://127.0.0.1:8898/mcp"
HARNESS_SESSION = "MCP Harness"
HARNESS_BASELINE_SAVE = "harness_fresh_start"
FOUNDATION = "Foundation (1\u202fm)"
GRASS_FIELDS_FACTORY_SITE = (-365.0, 2438.9)


class McpError(RuntimeError):
    """Raised when an MCP tool call fails or returns isError=true."""


class McpClient:
    def __init__(self, url: str = DEFAULT_MCP_URL, timeout: int = 90):
        self.url = url
        self.timeout = timeout
        self._id = 0

    def _post(self, payload: dict[str, Any], timeout: int | None = None) -> dict[str, Any]:
        data = json.dumps(payload).encode("utf-8")
        req = urllib.request.Request(
            self.url,
            data=data,
            headers={
                "Content-Type": "application/json",
                "Accept": "application/json, text/event-stream",
            },
        )
        with urllib.request.urlopen(req, timeout=timeout or self.timeout) as resp:
            return json.loads(resp.read().decode("utf-8"))

    def list_tools(self) -> list[dict[str, Any]]:
        self._id += 1
        res = self._post({"jsonrpc": "2.0", "id": self._id, "method": "tools/list", "params": {}})
        return res["result"]["tools"]

    def call_raw(
        self,
        tool: str,
        args: dict[str, Any] | None = None,
        *,
        timeout: int | None = None,
    ) -> tuple[dict[str, Any], list[dict[str, Any]], bool]:
        self._id += 1
        payload = {
            "jsonrpc": "2.0",
            "id": self._id,
            "method": "tools/call",
            "params": {"name": tool, "arguments": args or {}},
        }
        res = self._post(payload, timeout=timeout)
        if "error" in res:
            raise McpError(f"RPC error calling {tool}: {res['error']}")
        result = res.get("result", {})
        content = result.get("content", [])
        text = content[0].get("text", "{}") if content else "{}"
        images = [c for c in content if c.get("type") == "image"]
        is_error = bool(result.get("isError", False))
        try:
            parsed = json.loads(text)
        except json.JSONDecodeError:
            parsed = {"raw": text}
        return parsed, images, is_error

    def call(
        self,
        tool: str,
        args: dict[str, Any] | None = None,
        *,
        allow_error: bool = False,
        timeout: int | None = None,
    ) -> dict[str, Any]:
        parsed, _, is_error = self.call_raw(tool, args, timeout=timeout)
        if (is_error or (isinstance(parsed, dict) and "error" in parsed)) and not allow_error:
            raise McpError(f"{tool} failed: {json.dumps(parsed)}")
        return parsed

    def save_capture(self, node_id: str, args: dict[str, Any]) -> str:
        EVIDENCE_DIR.mkdir(parents=True, exist_ok=True)
        shot_args = {"max_width": 640, "format": "jpeg", "quality": 65, **args}
        parsed, images, is_error = self.call_raw("capture_view", shot_args)
        if is_error or not images:
            raise McpError(f"capture_view failed for {node_id}: {parsed}")
        out_path = EVIDENCE_DIR / f"{node_id}.jpg"
        out_path.write_bytes(base64.b64decode(images[0]["data"]))
        return f"harness/evidence/{node_id}.jpg"

    def save_screenshot(self, node_id: str) -> str:
        EVIDENCE_DIR.mkdir(parents=True, exist_ok=True)
        parsed, images, is_error = self.call_raw(
            "screenshot", {"max_width": 640, "format": "jpeg", "quality": 65}
        )
        if is_error or not images:
            raise McpError(f"screenshot failed for {node_id}: {parsed}")
        out_path = EVIDENCE_DIR / f"{node_id}_screen.jpg"
        out_path.write_bytes(base64.b64decode(images[0]["data"]))
        return f"harness/evidence/{node_id}_screen.jpg"


# ---------------------------------------------------------------------------
# Minimal stdlib YAML loader/updater for capabilities.yaml's fixed schema
# ---------------------------------------------------------------------------


def parse_capabilities(path: pathlib.Path) -> list[dict[str, Any]]:
    nodes: list[dict[str, Any]] = []
    cur: dict[str, Any] | None = None
    for raw_line in path.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#") or line == "nodes:":
            continue
        if line.startswith("- id:"):
            if cur:
                nodes.append(cur)
            cur = {"id": line.split(":", 1)[1].strip()}
            continue
        if cur is None or ":" not in line:
            continue
        k, v = line.split(":", 1)
        k, v = k.strip(), v.strip()
        if k == "wave":
            cur[k] = int(v)
        elif k in ("prerequisites", "tools"):
            inner = v.strip("[]").strip()
            cur[k] = [x.strip() for x in inner.split(",") if x.strip()] if inner else []
        elif k == "evidence":
            cur[k] = v.strip('"')
        else:
            cur[k] = v
    if cur:
        nodes.append(cur)
    return nodes


def update_capabilities_file(path: pathlib.Path, updates: dict[str, tuple[str, str]]) -> None:
    """Update status and evidence lines in-place, preserving comments and formatting."""
    lines = path.read_text(encoding="utf-8").splitlines()
    cur_id: str | None = None
    out: list[str] = []
    for line in lines:
        stripped = line.strip()
        if stripped.startswith("- id:"):
            cur_id = stripped.split(":", 1)[1].strip()
            out.append(line)
            continue
        if cur_id in updates and stripped.startswith("status:"):
            indent = line[: len(line) - len(line.lstrip())]
            out.append(f"{indent}status: {updates[cur_id][0]}")
            continue
        if cur_id in updates and stripped.startswith("evidence:"):
            indent = line[: len(line) - len(line.lstrip())]
            ev = updates[cur_id][1].replace("\\", "\\\\").replace('"', '\\"')
            out.append(f'{indent}evidence: "{ev}"')
            continue
        out.append(line)
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent, delete=False) as handle:
        temporary = pathlib.Path(handle.name)
        handle.write("\n".join(out) + "\n")
    try:
        temporary.chmod(path.stat().st_mode)
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)


def topo_sort(nodes: list[dict[str, Any]], wanted: set[str]) -> list[dict[str, Any]]:
    by_id = {n["id"]: n for n in nodes}
    if len(by_id) != len(nodes):
        raise ValueError("Capability IDs must be unique")
    ordered: list[dict[str, Any]] = []
    visiting: set[str] = set()
    visited: set[str] = set()

    def visit(nid: str) -> None:
        if nid in visited:
            return
        if nid in visiting:
            raise ValueError(f"Capability dependency cycle at {nid}")
        if nid not in by_id:
            raise ValueError(f"Unknown capability dependency: {nid}")
        visiting.add(nid)
        for dep in by_id[nid]["prerequisites"]:
            visit(dep)
        visiting.remove(nid)
        visited.add(nid)
        ordered.append(by_id[nid])

    for nid in [n["id"] for n in nodes if n["id"] in wanted]:
        visit(nid)
    return ordered


# ---------------------------------------------------------------------------
# World / inventory / polling helpers
# ---------------------------------------------------------------------------


def in_harness_world(info: dict[str, Any]) -> bool:
    return (
        info.get("sessionName") == HARNESS_SESSION
        and info.get("inMainMenu") is False
        and info.get("hasPawn") is True
    )


def wait_for_world(client: McpClient, previous_world_id: int, timeout_sec: int = 240) -> dict[str, Any]:
    deadline = time.monotonic() + timeout_sec
    last_err = ""
    while time.monotonic() < deadline:
        try:
            info = client.call("get_game_info", timeout=10, allow_error=True)
            world_id = info.get("worldId")
            if in_harness_world(info) and world_id is not None and world_id != previous_world_id:
                return info
            last_err = json.dumps(info)
        except (OSError, ValueError, McpError) as exc:  # Travel can interrupt HTTP.
            last_err = str(exc)
        time.sleep(3)
    raise McpError(f"{HARNESS_SESSION} did not finish loading within {timeout_sec}s: {last_err}")


def inv_counts(client: McpClient) -> dict[str, int]:
    inv = client.call("get_player_inventory")
    counts: dict[str, int] = {}
    for entry in inv.get("items", []):
        name = entry.get("item", "")
        counts[name] = counts.get(name, 0) + int(entry.get("count", 0))
    return counts


def ensure_items(client: McpClient, needed: list[dict[str, Any]]) -> None:
    """Give items so player holds at least the requested counts (for build/test cost)."""
    have = inv_counts(client)
    for req in needed:
        item = req["item"]
        want = int(req["count"])
        short = want - have.get(item, 0)
        if short > 0:
            res = client.call("give_item", {"item": item, "count": short})
            assert res.get("added", 0) >= short, f"Could not add {short}x {item}: {res}"
            have[item] = have.get(item, 0) + int(res["added"])


def clear_items_for_exact(client: McpClient, exact: list[dict[str, Any]]) -> None:
    """Ensure player holds exact counts of each requested item (useful for deduction asserts)."""
    have = inv_counts(client)
    for req in exact:
        item = req["item"]
        want = int(req["count"])
        diff = want - have.get(item, 0)
        if diff > 0:
            res = client.call("give_item", {"item": item, "count": diff})
            assert res.get("added", 0) >= diff, f"give_item shortfall for {item}: {res}"
        elif diff < 0:
            client.call("give_item", {"item": item, "count": diff})


def ground_z(client: McpClient, x: float, y: float) -> float:
    res = client.call("get_ground_z", {"x": x, "y": y})
    gz = res.get("groundZ_m")
    assert gz is not None, f"No ground surface at ({x}, {y})"
    return float(gz)


def build_with_recipe_cost(
    client: McpClient, query: str, x: float, y: float, z: float, yaw: float = 0.0, **extra: Any
) -> dict[str, Any]:
    """Ensure recipe cost is in inventory if known, then build (omitting dry_run!)."""
    recipes = client.call("list_recipes", {"item": query, "limit": 10}).get("items", [])
    chosen = None
    q_low = query.lower()
    for r in recipes:
        if not r.get("buildable"):
            continue
        prods = [p.get("item", "").lower() for p in r.get("products", [])]
        if q_low in prods or r.get("recipe", "").lower() == q_low:
            chosen = r
            break
    if not chosen:
        for r in recipes:
            if r.get("buildable"):
                chosen = r
                break
    if chosen and chosen.get("ingredients"):
        ensure_items(client, chosen["ingredients"])
    args: dict[str, Any] = {"query": query, "x": x, "y": y, "z": z, "yaw": yaw, **extra}
    args.pop("dry_run", None)
    return client.call("build", args)


def nearby_iron_nodes(client: McpClient, px: float, py: float) -> list[dict[str, Any]]:
    res = client.call("get_resource_nodes", {"resource": "Iron Ore", "limit": 2000})
    iron = [
        n for n in res.get("nodes", [])
        if n.get("resource", "").lower() == "iron ore" and n.get("isDeposit") is False
    ]
    assert iron, "No Iron Ore nodes returned by get_resource_nodes"
    iron.sort(key=lambda n: (n["x"] - px) ** 2 + (n["y"] - py) ** 2)
    return iron


def find_clear_flat_origin(client: McpClient, base_x: float, base_y: float) -> tuple[float, float, float]:
    """Return a foundation-grid-aligned origin near the player with clear vertical space."""
    gz = ground_z(client, base_x, base_y)
    ox = math.floor(base_x / 8.0) * 8.0 + 4.0
    oy = math.floor(base_y / 8.0) * 8.0 + 4.0
    # Elevate slightly above terrain so a flat platform sits cleanly without terrain clipping
    oz = gz + 2.5
    return ox, oy, oz


def build_platform(client: McpClient, ox: float, oy: float, oz: float, nx: int, ny: int) -> None:
    """Build an nx * ny grid of 8m x 8m x 1m foundations centered at (ox, oy) at plane oz."""
    # Ensure plenty of Concrete & Iron Plate for foundations
    ensure_items(
        client,
        [
            {"item": "Concrete", "count": nx * ny * 10 + 100},
            {"item": "Iron Plate", "count": nx * ny * 5 + 100},
        ],
    )
    for ix in range(nx):
        for iy in range(ny):
            fx = ox + ix * 8.0
            fy = oy + iy * 8.0
            client.call(
                "build",
                {
                    "query": FOUNDATION,
                    "x": fx,
                    "y": fy,
                    "z": oz,
                    "grid": 8,
                    "flat_z": oz,
                },
            )


def get_or_create_harness_session(client: McpClient, *, force_fresh: bool = False) -> dict[str, Any]:
    info = client.call("get_game_info")
    if "sessionName" not in info or "worldId" not in info:
        raise McpError("Install the harness mod build with sessionName and worldId in get_game_info")
    if in_harness_world(info) and not force_fresh:
        return {"action": "using_current_world", "save": HARNESS_BASELINE_SAVE, "info": info}

    saves = client.call("list_saves", {"session": HARNESS_SESSION, "limit": 500}).get("saves", [])
    baseline = next(
        (s for s in saves if s.get("saveName") == HARNESS_BASELINE_SAVE and s.get("sessionName") == HARNESS_SESSION),
        None,
    )
    if baseline:
        loaded = client.call("load_game", {"name": HARNESS_BASELINE_SAVE, "session": HARNESS_SESSION})
        if loaded.get("ok") is not True or loaded.get("sessionName") != HARNESS_SESSION:
            raise McpError(f"Could not load {HARNESS_SESSION} baseline: {loaded}")
        info = wait_for_world(client, info["worldId"])
        return {"action": "reloaded_baseline", "save": HARNESS_BASELINE_SAVE, "info": info}

    result = client.call(
        "new_game",
        {"session_name": HARNESS_SESSION, "starting_location": "Grass Fields", "skip_onboarding": True},
    )
    if result.get("ok") is not True:
        raise McpError(f"Could not create {HARNESS_SESSION}: {result}")
    info = wait_for_world(client, info["worldId"])
    for attempt in range(6):
        active = client.call("get_game_info")
        if not in_harness_world(active) or active.get("worldId") != info["worldId"]:
            raise McpError(f"Active world changed before saving the baseline: {active}")
        saved = client.call("save_game", {"name": HARNESS_BASELINE_SAVE}, allow_error=True)
        if saved.get("ok") is True and saved.get("sessionName") == HARNESS_SESSION:
            return {"action": "created_new_game", "save": HARNESS_BASELINE_SAVE, "info": info}
        # The pawn can spawn before the game's save directory is ready.
        if saved.get("message") != "Failed to save game, game has a invalid filename" or attempt == 5:
            raise McpError(f"Could not save {HARNESS_SESSION} baseline: {saved}")
        time.sleep(2)


# ---------------------------------------------------------------------------
# Wave 1 Scenarios (each returns a short assertion summary + evidence path)
# ---------------------------------------------------------------------------


def scenario_session_new_game(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    saves = client.call("list_saves", {"session": HARNESS_SESSION, "limit": 20}).get("saves", [])
    baseline = next((s for s in saves if s.get("saveName") == HARNESS_BASELINE_SAVE), None)
    assert baseline is not None, f"Missing baseline save {HARNESS_BASELINE_SAVE} in session {HARNESS_SESSION}"
    assert baseline.get("sessionName") == HARNESS_SESSION

    # Ensure we really are in the harness baseline (no accidental edits to AI v1).
    info = client.call("get_game_info")
    assert in_harness_world(info), f"Unexpected active world: {info}"
    prog = client.call("get_progression")
    assert prog["phase"]["currentIndex"] == 0, f"Expected fresh phase 0, got {prog['phase']}"
    buildables = client.call("get_buildables_summary")
    assert buildables["totalBuildables"] == 0, f"Expected 0 buildables in fresh world, got {buildables}"
    time.sleep(2)
    ev = client.save_capture("session_new_game", {"mode": "perspective"})
    return (
        f"{ctx.get('session_action', 'ok')}; phase=0; buildables=0; baseline={HARNESS_BASELINE_SAVE}",
        ev,
    )


def scenario_world_sensing(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    info = client.call("get_game_info")
    assert info.get("mapName") and info.get("hasPawn") is True
    ps = client.call("get_player_state")
    pos = ps["positionMeters"]
    assert all(k in pos for k in ("x", "y", "z"))
    ctx["player_pos"] = pos
    gz = ground_z(client, pos["x"], pos["y"])
    nodes = client.call("get_resource_nodes", {"limit": 500})
    assert nodes.get("totalNodes", 0) > 10, f"Too few resource nodes: {nodes.get('totalNodes')}"
    iron = nearby_iron_nodes(client, pos["x"], pos["y"])[0]
    ev_top = client.save_capture(
        "world_sensing",
        {"mode": "top_down", "x": pos["x"], "y": pos["y"], "z": gz, "span_m": 120, "height_m": 100},
    )
    ev_perspective = client.save_capture("world_sensing_perspective", {"mode": "perspective"})
    ev_screen = client.save_screenshot("world_sensing")
    return (
        f"pos=({pos['x']:.1f},{pos['y']:.1f},{pos['z']:.1f}) gz={gz:.1f} nodes={nodes['totalNodes']} nearestIron=({iron['x']:.1f},{iron['y']:.1f})",
        f"{ev_top}, {ev_perspective}, {ev_screen}",
    )


def scenario_foundations_and_dismantle(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    pos = ctx.get("player_pos") or client.call("get_player_state")["positionMeters"]
    ox, oy, oz = find_clear_flat_origin(client, pos["x"] + 24.0, pos["y"])
    ensure_items(client, [{"item": "Concrete", "count": 50}, {"item": "Iron Plate", "count": 25}])
    b1 = client.call(
        "build", {"query": FOUNDATION, "x": ox, "y": oy, "z": oz, "grid": 8, "flat_z": oz}
    )
    b2 = client.call(
        "build", {"query": FOUNDATION, "x": ox + 8.0, "y": oy, "z": oz, "grid": 8, "flat_z": oz}
    )
    assert "built" in b1 and "built" in b2
    lw = client.call("lightweight_list", {"x": ox + 4.0, "y": oy, "z": oz, "radius_m": 20})
    expected = {(ox, oy, round(oz, 1)), (ox + 8, oy, round(oz, 1))}
    located = {(item["x"], item["y"], item["z"]) for item in lw["items"]}
    assert located == expected, f"Expected two grid-aligned foundations at {expected}, got {lw}"
    ev = client.save_capture(
        "foundations_and_dismantle",
        {"mode": "top_down", "x": ox + 4, "y": oy, "z": oz, "span_m": 36, "height_m": 24},
    )

    rm = client.call("lightweight_remove", {"x": ox + 4.0, "y": oy, "z": oz, "radius_m": 20})
    assert rm.get("removed", 0) >= 2, f"Expected >=2 removed lightweights, got {rm}"
    lw_after = client.call("lightweight_list", {"x": ox + 4.0, "y": oy, "z": oz, "radius_m": 20})
    assert lw_after.get("total", 0) == 0, f"Foundations remained after remove: {lw_after}"

    # Use the flatter ground just south of the foundation site.
    sx, sy = ox, oy - 8
    sz = ground_z(client, sx, sy) + 0.2
    st = build_with_recipe_cost(client, "Storage Container", sx, sy, sz)
    at = st["at"]
    dm = client.call("dismantle", {**at, "radius_m": 5, "name": "Storage"})
    assert dm.get("dismantled") == st["built"], f"Dismantled the wrong actor: {dm}"
    nearby = {"name": st["built"], **{f"near_{k}": v for k, v in at.items()}, "radius_m": 5}
    deadline = time.monotonic() + 5
    while client.call("find_buildables", nearby)["totalMatches"]:
        assert time.monotonic() < deadline, f"Storage Container did not dismantle: {dm}"
        time.sleep(0.25)

    return f"lw_built=2 lw_removed={rm['removed']} actor_dismantled={dm['dismantled']}", ev


def scenario_hub_milestone_real(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    pos = ctx.get("player_pos") or client.call("get_player_state")["positionMeters"]
    ox, oy, oz = find_clear_flat_origin(client, pos["x"] + 28.0, pos["y"] + 28.0)
    build_platform(client, ox, oy, oz, 4, 4)
    ctx["platform_origin"] = (ox, oy, oz)

    hub_x, hub_y, hub_z = ox + 12.0, oy + 12.0, oz + 0.6
    hub_built = build_with_recipe_cost(client, "The HUB", hub_x, hub_y, hub_z)
    assert "built" in hub_built, f"Failed to build The HUB: {hub_built}"
    prog = client.call("get_progression")
    assert prog["hub"]["tradingPostBuilt"] is True, f"HUB not detected: {prog['hub']}"

    # Query Tier 1 available milestones dynamically from live game data.
    schems = client.call("list_schematics", {"type": "milestone", "tier": 1, "state": "available", "limit": 50})
    candidates = [s for s in schems.get("schematics", []) if not s.get("purchased") and s.get("cost")]
    assert candidates, f"No available Tier 1 milestones found: {schems}"
    candidates.sort(key=lambda s: sum(c["count"] for c in s["cost"]))
    target = candidates[0]
    t_class = target["class"]
    t_cost = target["cost"]

    sel = client.call("select_milestone", {"schematic": t_class})
    assert sel.get("ok") is True and sel.get("isActive") is True, f"select_milestone failed: {sel}"

    # Verify inventory deduction on the real path: set exact item counts in player inventory.
    clear_items_for_exact(client, t_cost)
    before_inv = inv_counts(client)
    sub = client.call(
        "submit_milestone",
        {"schematic": t_class, "from_player_inventory": True, "launch": True},
    )
    after_inv = inv_counts(client)
    assert sub.get("isPaidOff") is True, f"Milestone not paid off: {sub}"
    assert sub.get("purchased") is True, f"Milestone not purchased after launch: {sub}"
    assert sub.get("launched") is True, f"HUB freighter did not launch: {sub}"
    for req in t_cost:
        item = req["item"]
        delta = before_inv.get(item, 0) - after_inv.get(item, 0)
        assert delta == req["count"], f"Inventory deduction mismatch for {item}: expected {req['count']}, got {delta}"

    # Wait a moment so freighter/HUB state settles, then capture evidence.
    ev = client.save_capture(
        "hub_milestone_real",
        {"mode": "perspective", "x": hub_x - 20, "y": hub_y - 22, "z": hub_z + 14, "yaw": 48, "pitch": -26},
    )
    ctx["hub_milestone"] = t_class
    return (
        f"HUB built; milestone={target['name']} ({t_class}) paid={len(t_cost)} items deducted & purchased=True",
        ev,
    )


def scenario_basic_power_and_automation(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    recipes = client.call("list_recipes", {"item": "Miner Mk.1"})["items"]
    miner_recipe = next(r for r in recipes if r.get("buildable"))
    ensure_items(client, miner_recipe["ingredients"])

    # 1. Miner Mk.1 on Iron Ore node
    site_x, site_y = GRASS_FIELDS_FACTORY_SITE
    for iron in nearby_iron_nodes(client, site_x, site_y)[:20]:
        ix, iy, iz = iron["x"], iron["y"], iron["z"]
        client.call("teleport_player", {"x": ix - 14, "y": iy - 14, "z": iz + 5})
        time.sleep(2)
        placement = {
            "query": "Miner Mk.1", "x": ix, "y": iy, "z": iz, "yaw": 0,
            "allow_synthetic_node_placement": True,
        }
        probe = client.call("build", {**placement, "dry_run": True})
        if probe.get("valid") is True and probe.get("nodeSnap") is True:
            miner = client.call("build", placement)
            break
    else:
        raise McpError(f"No suitable miner placement among the 20 nearest iron nodes: {probe}")
    mx, my, mz = miner["at"]["x"], miner["at"]["y"], miner["at"]["z"]

    # Flat foundation strip east of the miner for Smelter -> Constructor -> Storage + Biomass Burner
    ox = mx + 16.0
    oy = my
    oz = mz + 0.5
    build_platform(client, ox, oy - 8.0, oz - 0.5, 5, 3)

    # 2. Smelter (Iron Ingot)
    smelter = build_with_recipe_cost(client, "Smelter", ox, oy, oz + 0.1, yaw=0)
    sx, sy, sz = smelter["at"]["x"], smelter["at"]["y"], smelter["at"]["z"]
    r_sm = client.call("set_recipe", {"x": sx, "y": sy, "z": sz, "product": "Iron Ingot", "radius_m": 8})
    assert r_sm.get("recipeSet") is True

    # 3. Constructor (Iron Plate)
    ctor = build_with_recipe_cost(client, "Constructor", ox + 14.0, oy, oz + 0.1, yaw=0)
    cx, cy, cz = ctor["at"]["x"], ctor["at"]["y"], ctor["at"]["z"]
    r_ct = client.call("set_recipe", {"x": cx, "y": cy, "z": cz, "product": "Iron Plate", "radius_m": 8})
    assert r_ct.get("recipeSet") is True

    # 4. Storage Container
    stor = build_with_recipe_cost(client, "Storage Container", ox + 28.0, oy + 8.0, oz + 0.1, yaw=0)
    tx, ty, tz = stor["at"]["x"], stor["at"]["y"], stor["at"]["z"]

    # 5. Belts: Miner -> Smelter -> Constructor -> Storage
    ensure_items(client, [{"item": "Iron Plate", "count": 200}])
    area = {"near_x": ox + 8, "near_y": oy, "near_z": oz, "radius_m": 60}
    machines = {m["class"]: m for m in client.call("get_machine_status", area)["machines"]}
    for source, target in [(miner, smelter), (smelter, ctor), (ctor, stor)]:
        output = next(p for p in machines[source["built"]]["connections"] if p["dir"] == "out")
        input_port = next(p for p in machines[target["built"]]["connections"] if p["dir"] == "in")
        belt = client.call(
            "build_belt",
            {
                **{f"from_{axis}": output[f"c{axis}"] for axis in ("x", "y", "z")},
                **{f"to_{axis}": input_port[f"c{axis}"] for axis in ("x", "y", "z")},
                "radius_m": 1,
                "query": "Conveyor Belt Mk.1",
            },
        )
        assert belt["from"]["class"] == source["built"] and belt["to"]["class"] == target["built"], belt

    # 6. Biomass Burner + fuel + Power Pole Mk.1 + Wires
    biomass_recipes = client.call("list_recipes", {"item": "Biomass Burner"})["items"]
    biomass = next(r for r in biomass_recipes if r["recipe"] == "Recipe_GeneratorBiomass_Automated_C")
    ensure_items(client, biomass["ingredients"])
    gen = build_with_recipe_cost(client, "Desc_GeneratorBiomass_Automated_C", ox + 7.0, oy + 10.0, oz + 0.1, yaw=0)
    gx, gy, gz_g = gen["at"]["x"], gen["at"]["y"], gen["at"]["z"]
    fuel = client.call("give_item", {"item": "Solid Biofuel", "count": 50, "storage_x": gx, "storage_y": gy, "storage_z": gz_g})
    assert fuel.get("added") == 50 and fuel.get("target") == gen["built"], f"Could not fuel Biomass Burner: {fuel}"

    pole_recipe = next(r for r in client.call("list_recipes", {"item": "Power Pole Mk.1"})["items"] if r.get("buildable"))
    ensure_items(client, pole_recipe["ingredients"])
    for dx, dy in ((7, 4), (8, 5), (5, 6), (9, 7), (0, 9), (14, 8)):
        pole_x, pole_y = ox + dx, oy + dy
        placement = {"query": "Power Pole Mk.1", "x": pole_x, "y": pole_y, "z": ground_z(client, pole_x, pole_y) + 0.2}
        probe = client.call("build", {**placement, "dry_run": True})
        if probe.get("valid") is True:
            pole = client.call("build", placement)
            break
    else:
        raise McpError(f"No suitable power pole placement near the factory: {probe}")
    px, py, pz = pole["at"]["x"], pole["at"]["y"], pole["at"]["z"]
    ensure_items(client, [{"item": "Cable", "count": 100}])
    machines = {m["class"]: m for m in client.call("get_machine_status", area)["machines"]}
    for machine in (gen, miner, smelter, ctor):
        socket = machines[machine["built"]]["powerSockets"][0]
        wire = client.call(
            "wire",
            {"x1": px, "y1": py, "z1": pz, "x2": socket["px"], "y2": socket["py"], "z2": socket["pz"], "r1": 8, "r2": 1},
        )
        assert wire.get("sameCircuit") is True and wire["b"]["class"] == machine["built"], wire

    # Wait for ore -> ingot -> plate pipeline to produce items in storage.
    plates = 0
    last_power: dict[str, Any] = {}
    # Allow for the miner's startup and the first items to traverse all three belts.
    deadline = time.monotonic() + 150
    while time.monotonic() < deadline:
        last_power = client.call("power_check", {"near_x": ox + 10, "near_y": oy, "radius_m": 50})
        st_res = client.call("list_storages", {"near_x": tx, "near_y": ty, "near_z": tz, "radius_m": 10, "include_empty": True})
        for s in st_res.get("storages", []):
            for it in s.get("items", []):
                if it.get("item") == "Iron Plate":
                    plates += int(it.get("count", 0))
        if plates >= 1:
            break
        plates = 0
        time.sleep(5)

    gens = last_power.get("generators", [])
    assert gens and any(g.get("canStart") for g in gens), f"No active generator: {last_power}"
    consumers = {c["owner"]: c for c in last_power["powerConsumers"]}
    assert all(consumers[b["built"]]["actual"] > 0 for b in (miner, smelter, ctor)), last_power
    if plates < 1:
        state = client.call("get_machine_status", {**area, "include_inventory": True})
        raise AssertionError(f"No Iron Plates reached storage. Power: {last_power}; machines: {state}")
    ms = client.call("get_machine_status", {"near_x": cx, "near_y": cy, "near_z": cz, "radius_m": 10})
    assert ms.get("machines"), "Constructor missing from get_machine_status"
    ev = client.save_capture(
        "basic_power_and_automation",
        {"mode": "top_down", "x": ox + 8, "y": oy + 2, "z": oz, "span_m": 104, "height_m": 70},
    )
    actual_mw = sum(consumers[b["built"]]["actual"] for b in (miner, smelter, ctor))
    return f"consumption={actual_mw:.1f} MW; Iron Plates in storage={plates}", ev


def scenario_mam_research_real(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    if "platform_origin" in ctx:
        ox, oy, oz = ctx["platform_origin"]
        mx, my, mz = ox - 2.0, oy + 12.0, oz + 0.6
    else:
        pos = client.call("get_player_state")["positionMeters"]
        mx, my = pos["x"] + 12.0, pos["y"] + 12.0
        mz = ground_z(client, mx, my) + 0.5
    client.call("teleport_player", {"x": mx - 6, "y": my - 6, "z": mz + 2})
    time.sleep(1)

    mam_built = build_with_recipe_cost(client, "MAM", mx, my, mz)
    assert "built" in mam_built, f"Failed to build MAM: {mam_built}"
    mx, my, mz = (mam_built["at"][k] for k in ("x", "y", "z"))

    mam = client.call("get_mam_status", {"include_nodes": True})
    assert mam.get("treeCount", 0) > 0, f"No MAM research trees found: {mam}"

    # Find the shortest-duration initiatable non-event research node across any tree.
    # If all trees are locked at tier 0/1, unlock Alien Organisms or Caterium tree via unlock_mam_tree only for visibility.
    def find_candidate(status: dict[str, Any]) -> tuple[dict[str, Any], dict[str, Any]] | None:
        cands = []
        for t in status.get("trees", []):
            if t.get("isEventTree"):
                continue
            for n in t.get("nodes", []):
                if n.get("purchased") or n.get("isResearching") or n.get("isComplete"):
                    continue
                duration = float(n.get("timeToComplete", 0))
                if n.get("canInitiate") and n.get("cost") and duration > 0:
                    cands.append((duration, t, n))
        cands.sort(key=lambda x: x[0])
        return (cands[0][1], cands[0][2]) if cands else None

    pick = find_candidate(mam)
    if not pick:
        # Unlock one starter tree (first non-event locked tree) so we can run a real research timer & cost deduction.
        locked = [t for t in mam.get("trees", []) if not t.get("isEventTree") and not t.get("isUnlocked")]
        assert locked, f"No MAM tree candidates available: {mam}"
        client.call("unlock_mam_tree", {"tree": locked[0]["class"], "unlock_all_nodes": False})
        mam = client.call("get_mam_status", {"include_nodes": True})
        pick = find_candidate(mam)
    assert pick is not None, f"Still no initiatable MAM node found: {json.dumps(mam)[:800]}"
    tree, node = pick
    schem = node["schematicClass"]
    cost = node["cost"]
    wait_s = max(5.0, float(node.get("timeToComplete", 3.0)) + 2.0)

    clear_items_for_exact(client, cost)
    before_inv = inv_counts(client)
    started = client.call("start_mam_research", {"schematic": schem, "tree": tree["class"]})
    assert started.get("isResearching") is True and started.get("timeLeft", 0) > 0, (
        f"MAM timer did not start: {started}"
    )
    after_inv = inv_counts(client)
    for req in cost:
        delta = before_inv.get(req["item"], 0) - after_inv.get(req["item"], 0)
        assert delta == req["count"], f"MAM cost mismatch for {req['item']}: expected {req['count']}, got {delta}"

    # Wait for the shortest available research to finish on the game's own timer.
    deadline = time.monotonic() + wait_s + 15.0
    done = False
    while time.monotonic() < deadline:
        st = client.call("get_mam_status", {"tree": tree["class"], "include_nodes": True})
        cur_node = next(
            (n for t in st.get("trees", []) for n in t.get("nodes", []) if n["schematicClass"] == schem),
            None,
        )
        if cur_node and cur_node.get("isComplete"):
            done = True
            break
        time.sleep(1.5)
    assert done, f"MAM research {schem} did not complete within timer"

    claimed = client.call("claim_mam_research", {"schematic": schem, "finish_now": False})
    assert claimed.get("purchased") is True, f"MAM research not purchased after claim: {claimed}"
    ev = client.save_capture(
        "mam_research_real",
        {"mode": "perspective", "x": mx - 8, "y": my - 8, "z": mz + 6, "yaw": 45, "pitch": -28},
    )
    return f"tree={tree['name']} node={node['name']} ({schem}) cost_deducted & claimed=True", ev


def commerce_site(client: McpClient, x: float, y: float) -> tuple[float, float, float]:
    client.call("teleport_player", {"x": x - 10, "y": y - 10, "z": -31})
    time.sleep(2)
    return find_clear_flat_origin(client, x, y)


def belt_from_container(client: McpClient, feeder: dict[str, Any], machine: dict[str, Any]) -> None:
    source = machine_status_at(client, feeder["at"], feeder["built"])
    target = machine_status_at(client, machine["at"], machine["built"])
    outlet = next(p for p in source["connections"] if p["dir"] == "out")
    inlet = next(p for p in target["connections"] if p["dir"] == "in")
    ensure_items(client, [{"item": "Iron Plate", "count": 100}])
    belt = client.call("build_belt", {
        **{f"from_{axis}": outlet[f"c{axis}"] for axis in ("x", "y", "z")},
        **{f"to_{axis}": inlet[f"c{axis}"] for axis in ("x", "y", "z")},
        "radius_m": 1, "query": "Conveyor Belt Mk.1",
    })
    assert belt["from"]["class"] == feeder["built"] and belt["to"]["class"] == machine["built"], belt


def scenario_awesome_sink_and_shop(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    client.call("unlock_schematic", {"schematic": "Schematic_2-5_C"})
    pos = ctx["player_pos"]
    ox, oy, _ = commerce_site(client, pos["x"] + 56, pos["y"] + 140)
    # Clear the tallest terrain at this fixture without tracing through streamed foliage.
    oz = -25.16
    build_platform(client, ox, oy, oz, 6, 6)
    sink = build_with_recipe_cost(client, "AWESOME Sink", ox + 8, oy + 32, oz + 0.6, yaw=180, flat_z=oz + 0.51)
    shop = build_with_recipe_cost(client, "AWESOME Shop", ox + 32, oy + 32, oz + 0.6)
    storage = build_with_recipe_cost(client, "Storage Container", ox + 8, oy + 8, oz + 0.6)
    biomass = next(
        r for r in client.call("list_recipes", {"item": "Biomass Burner"})["items"]
        if r["recipe"] == "Recipe_GeneratorBiomass_Automated_C"
    )
    ensure_items(client, biomass["ingredients"])
    burner = build_with_recipe_cost(client, "Desc_GeneratorBiomass_Automated_C", ox + 27, oy + 16, oz + 0.6)
    fuel = client.call("give_item", {
        **{f"storage_{axis}": burner["at"][axis] for axis in ("x", "y", "z")},
        "item": "Solid Biofuel", "count": 100,
    })
    assert fuel["target"] == burner["built"] and fuel["added"] == 100, fuel
    source = machine_status_at(client, burner["at"], burner["built"])["powerSockets"][0]
    dest = machine_status_at(client, sink["at"], sink["built"])["powerSockets"][0]
    ensure_items(client, [{"item": "Cable", "count": 20}])
    assert client.call("wire", {
        **{f"{a}1": source[f"p{a}"] for a in ("x", "y", "z")},
        **{f"{a}2": dest[f"p{a}"] for a in ("x", "y", "z")},
        "r1": 1, "r2": 1,
    })["sameCircuit"]
    belt_from_container(client, storage, sink)
    before = client.call("get_sink_status")
    stocked = client.call("give_item", {
        **{f"storage_{axis}": storage["at"][axis] for axis in ("x", "y", "z")},
        "item": "Turbo Motor", "count": 6,
    })
    assert stocked["target"] == storage["built"] and stocked["added"] == 6, stocked

    options = client.call("list_schematics", {
        "type": "resource_sink", "state": "available", "limit": 400, "include_unlocks": True,
    })["schematics"]
    choices = [item for item in options if not item["purchased"] and item["cost"] and item["unlocks"]]
    assert choices, "No paid shop schematics with recipe unlocks were available"
    chosen = min(choices, key=lambda item: (sum(i["count"] for i in item["cost"]), item["name"]))
    price = sum(i["count"] for i in chosen["cost"])
    deadline = time.monotonic() + 65
    while True:
        state = client.call("get_sink_status")
        if state["points"] > before["points"] and state["couponsAvailable"] >= before["couponsAvailable"] + price:
            break
        assert time.monotonic() < deadline, state
        time.sleep(2)
    printed = client.call("claim_sink_coupons", {**sink["at"], "count": price})
    assert printed["printed"] == price and printed["moved"] == price, printed
    purchased = client.call("buy_sink_schematic", {**shop["at"], "schematic": chosen["class"]})
    assert purchased["purchased"] and purchased["spent"] == price, purchased
    after = client.call("list_schematics", {"type": "resource_sink", "query": chosen["class"], "limit": 3})
    assert after["schematics"][0]["purchased"], after
    ev = client.save_capture("awesome_sink_and_shop", {
        "mode": "perspective", "x": ox - 10, "y": oy - 8, "z": oz + 14, "yaw": 35, "pitch": -25,
    })
    return f"{state['points'] - before['points']} sink points; printed and spent {price} coupons on {chosen['name']}", ev


def scenario_dimensional_depot(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    unlocked = client.call("unlock_schematic", {"schematic": "Research_Alien_CentralStorage_C"})
    assert unlocked["purchased"], unlocked
    pos = ctx["player_pos"]
    ox, oy, oz = commerce_site(client, pos["x"] + 128, pos["y"] + 150)
    build_platform(client, ox, oy, oz, 4, 3)
    uploader = build_with_recipe_cost(client, "Dimensional Depot Uploader", ox + 8, oy + 8, oz + 0.6)
    storage = build_with_recipe_cost(client, "Storage Container", ox + 24, oy + 8, oz + 0.6)
    belt_from_container(client, storage, uploader)
    before = client.call("get_depot_status")
    count_before = inventory_item_count(before["items"], "Wire")
    assert before["uploaders"] >= 1, before
    stocked = client.call("give_item", {
        **{f"storage_{axis}": storage["at"][axis] for axis in ("x", "y", "z")},
        "item": "Wire", "count": 8,
    })
    assert stocked["target"] == storage["built"] and stocked["added"] == 8, stocked
    deadline = time.monotonic() + max(40, 8 * before["uploadSecondsPerItem"] + 20)
    while True:
        state = client.call("get_depot_status")
        amount = inventory_item_count(state["items"], "Wire")
        if amount >= count_before + 8:
            break
        assert time.monotonic() < deadline, state
        time.sleep(2)
    on_player = inv_counts(client).get("Wire", 0)
    result = client.call("withdraw_depot", {"item": "Wire", "count": 3})
    assert result["moved"] == 3 and result["playerCount"] == on_player + 3 and result["depotCount"] == amount - 3, result
    ev = client.save_capture("dimensional_depot", {
        "mode": "perspective", "x": ox - 6, "y": oy - 11, "z": oz + 12, "yaw": 35, "pitch": -25,
    })
    return f"8 Wire uploaded by belt; withdrew 3 to player inventory; {result['depotCount']} remain", ev


def scenario_space_elevator_phase1_real(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    pos = ctx.get("player_pos") or client.call("get_player_state")["positionMeters"]
    ox, oy, oz = pos["x"] - 64.0, pos["y"] + 48.0, ground_z(client, pos["x"] - 64.0, pos["y"] + 48.0) + 3.0
    client.call("teleport_player", {"x": ox - 20, "y": oy - 20, "z": oz + 6})
    time.sleep(2)
    build_platform(client, ox, oy, oz, 6, 6)

    ex, ey, ez = ox + 20.0, oy + 20.0, oz + 0.6
    elev_built = build_with_recipe_cost(client, "Space Elevator", ex, ey, ez)
    assert "built" in elev_built, f"Failed to build Space Elevator: {elev_built}"

    se = client.call("get_space_elevator")
    assert se.get("built") is True, f"Space Elevator not detected: {se}"
    phase_before = int(se["currentPhaseIndex"])
    target_before = int(se["targetPhaseIndex"])
    assert (phase_before, target_before) == (0, 1), f"Expected a fresh Phase 1 target: {se}"
    rem_costs = se.get("remainingCosts", [])
    assert rem_costs, f"No remaining phase costs returned: {se}"
    ports = [p for p in se.get("inputPorts", []) if p["dir"] == "in" and not p["connected"]]
    assert ports, f"No inputPorts returned for Space Elevator: {se}"

    # Use the south-facing row of ports. A yaw-zero container outputs north.
    ex, ey, ez = (se["location"][axis] for axis in ("x", "y", "z"))
    port = min(ports, key=lambda p: (p["y"], abs(p["x"] - ex - 15)))
    sx, sy = port["x"], port["y"] - 18.0
    stor = build_with_recipe_cost(client, "Storage Container", sx, sy, ground_z(client, sx, sy) + 0.2)
    st_at = stor["at"]
    area = {f"near_{axis}": st_at[axis] for axis in ("x", "y", "z")}
    stor_status = next(
        m for m in client.call("get_machine_status", {**area, "radius_m": 3})["machines"]
        if m["class"] == stor["built"]
    )
    output = next(p for p in stor_status["connections"] if p["dir"] == "out")
    ensure_items(client, [{"item": "Iron Plate", "count": 100}])
    belt = client.call(
        "build_belt",
        {
            **{f"from_{axis}": output[f"c{axis}"] for axis in ("x", "y", "z")},
            **{f"to_{axis}": port[axis] for axis in ("x", "y", "z")},
            "radius_m": 1, "query": "Conveyor Belt Mk.1",
        },
    )
    assert "SpaceElevator" in belt["to"]["class"], belt

    # Feed exact Phase 1 items into the storage container so the real conveyor belt delivers them.
    for rc in rem_costs:
        if int(rc.get("remaining", 0)) > 0:
            res = client.call(
                "give_item",
                {
                    "item": rc["class"],
                    "count": int(rc["remaining"]),
                    "storage_x": st_at["x"], "storage_y": st_at["y"], "storage_z": st_at["z"],
                },
            )
            assert res.get("added") == int(rc["remaining"]) and res.get("target") == stor["built"], res

    # Mk.1 delivers one item per second, with time for factory setup and polling.
    total_items = sum(int(rc.get("remaining", 0)) for rc in rem_costs)
    wait_budget = max(60, int(total_items * 1.6) + 30)
    deadline = time.time() + wait_budget
    ready = False
    se_now: dict[str, Any] = se
    while time.time() < deadline:
        se_now = client.call("get_space_elevator")
        if se_now.get("isReadyToUpgrade") or se_now.get("readyToGoToNextPhase"):
            ready = True
            break
        time.sleep(5)
    assert ready, f"Space Elevator did not consume belted Phase 1 items within {wait_budget}s: {se_now}"

    assert all(rc["remaining"] == 0 for rc in se_now["remainingCosts"]), se_now
    sub = client.call("submit_space_elevator", {"pay_remaining": False, "launch": True})
    assert sub.get("paidTotal") == 0 and sub.get("launched") is True, sub
    # Wait briefly if an upgrade timer runs before phase index flips.
    phase_after = int(sub.get("phaseAfter", phase_before))
    if phase_after == phase_before:
        deadline2 = time.time() + 45
        while time.time() < deadline2:
            se_after = client.call("get_space_elevator")
            phase_after = int(se_after.get("currentPhaseIndex", phase_before))
            if phase_after > phase_before:
                break
            time.sleep(2)
    assert phase_after == target_before, f"Phase 1 did not advance ({phase_before} -> {phase_after}): {sub}"
    progression = client.call("get_progression")["phase"]
    assert progression["currentIndex"] == 1 and progression["targetIndex"] == 2, progression

    ev = client.save_capture(
        "space_elevator_phase1_real",
        {"mode": "perspective", "x": ex - 38, "y": ey - 42, "z": ez + 28, "yaw": 48, "pitch": -24},
    )
    return f"belted={total_items} items; Phase 1 launched; Phase 2 is the next target", ev


def machine_status_at(client: McpClient, at: dict[str, float], class_name: str) -> dict[str, Any]:
    area = {f"near_{axis}": at[axis] for axis in ("x", "y", "z")}
    result = client.call(
        "get_machine_status", {**area, "radius_m": 1, "class": class_name, "include_inventory": True},
    )
    assert len(result["machines"]) == 1, result
    return result["machines"][0]


def inventory_item_count(stacks: list[dict[str, Any]], item: str) -> int:
    return sum(s["count"] for s in stacks if s["item"] == item)


def scenario_machine_inventory_and_recipe(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    pos = ctx["player_pos"]
    ox, oy, oz = find_clear_flat_origin(client, pos["x"] + 70, pos["y"] + 85)
    client.call("teleport_player", {"x": ox - 8, "y": oy - 8, "z": oz + 2})
    time.sleep(2)
    build_platform(client, ox, oy, oz, 3, 3)
    constructor = build_with_recipe_cost(client, "Constructor", ox + 4, oy + 4, oz + 0.6)
    at = constructor["at"]
    class_name = constructor["built"]
    client.call("configure_machine", {**at, "standby": True})

    catalog = client.call(
        "list_schematics", {"type": "alternate", "query": "Cast Screws", "include_unlocks": True},
    )["schematics"]
    assert len(catalog) == 1 and len(catalog[0]["unlocks"]) == 1, catalog
    alternate = catalog[0]["unlocks"][0]["recipe"]
    assert client.call("unlock_schematic", {"schematic": catalog[0]["class"]})["purchased"]
    for recipe in ("Recipe_Screw_C", alternate):
        selected = client.call("set_recipe", {**at, "recipe": recipe})
        assert selected["recipe"] == recipe, selected
        observed = machine_status_at(client, at, class_name)
        assert observed["recipe"] == recipe and observed["recipeProducts"][0]["item"] == "Screws", observed

    ingredients = client.call("list_recipes", {"item": "Screws", "limit": 30})["items"]
    formula = next(r for r in ingredients if r["recipe"] == alternate)
    ore = formula["ingredients"][0]
    output = formula["products"][0]
    quantity = 20 * ore["count"]
    ensure_items(client, [{"item": ore["item"], "count": quantity}])
    before = inv_counts(client).get(ore["item"], 0)
    moved = client.call("transfer_machine_item", {**at, "slot": "input", "item": ore["item"], "count": quantity})
    assert moved["moved"] == quantity and moved["playerCount"] == before - quantity, moved
    assert inventory_item_count(machine_status_at(client, at, class_name)["inputInventory"], ore["item"]) == quantity
    returned = client.call("transfer_machine_item", {
        **at, "slot": "input", "item": ore["item"], "count": ore["count"], "to_machine": False,
    })
    assert returned["moved"] == ore["count"] and returned["playerCount"] == before - quantity + ore["count"], returned

    biomass = next(
        r for r in client.call("list_recipes", {"item": "Biomass Burner"})["items"]
        if r["recipe"] == "Recipe_GeneratorBiomass_Automated_C"
    )
    ensure_items(client, biomass["ingredients"])
    burner = build_with_recipe_cost(client, "Desc_GeneratorBiomass_Automated_C", ox + 16, oy + 12, oz + 0.6)
    fueled = client.call("give_item", {
        "item": "Solid Biofuel", "count": 50, **{f"storage_{k}": v for k, v in burner["at"].items()},
    })
    assert fueled["target"] == burner["built"] and fueled["added"] == 50, fueled
    ensure_items(client, [{"item": "Cable", "count": 20}])
    supply = machine_status_at(client, burner["at"], burner["built"])["powerSockets"][0]
    load = machine_status_at(client, at, class_name)["powerSockets"][0]
    client.call("wire", {
        **{f"{axis}1": supply[f"p{axis}"] for axis in ("x", "y", "z")},
        **{f"{axis}2": load[f"p{axis}"] for axis in ("x", "y", "z")},
        "r1": 1, "r2": 1,
    })
    client.call("configure_machine", {**at, "standby": False})

    deadline = time.monotonic() + 55
    while True:
        state = machine_status_at(client, at, class_name)
        if inventory_item_count(state["outputInventory"], output["item"]) >= output["count"]:
            break
        assert time.monotonic() < deadline, state
        time.sleep(1)
    assert state["hasPower"] and state["productivity"] > 0, state
    power = client.call("power_check", {"near_x": at["x"], "near_y": at["y"], "radius_m": 2})
    actual = next(p["actual"] for p in power["powerConsumers"] if p["owner"] == class_name)
    assert actual > 0, power
    client.call("configure_machine", {**at, "standby": True})
    before = inv_counts(client).get(output["item"], 0)
    withdrawn = client.call("transfer_machine_item", {
        **at, "slot": "output", "item": output["item"], "count": output["count"], "to_machine": False,
    })
    assert withdrawn["moved"] == output["count"] and withdrawn["playerCount"] == before + output["count"], withdrawn

    ctx["machine_inventory_test"] = (at, class_name, output, actual)
    evidence = client.save_capture("machine_inventory_and_recipe", {
        "mode": "perspective", "x": at["x"] - 13, "y": at["y"] - 14, "z": at["z"] + 9, "yaw": 47, "pitch": -24,
    })
    return f"{alternate} selected; {quantity} inputs added; {output['count']} {output['item']} withdrawn", evidence


def scenario_overclock_and_somersloop(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    at, class_name, output, normal_mw = ctx["machine_inventory_test"]
    for schematic in ("Research_PowerSlugs_2_C", "Research_Alien_ProductionBooster_C"):
        assert client.call("unlock_schematic", {"schematic": schematic})["purchased"]

    for item in ("Power Shard", "Somersloop"):
        ensure_items(client, [{"item": item, "count": 1}])
        inserted = client.call("transfer_machine_item", {**at, "slot": "potential", "item": item, "count": 1})
        assert inserted["moved"] == 1, inserted
        inventory = machine_status_at(client, at, class_name)["potentialInventory"]
        assert inventory_item_count(inventory, item) == 1, inventory

    settings = client.call("configure_machine", {
        **at, "clock_percent": 150, "production_multiplier": 2, "standby": False,
    })
    assert settings["pendingClockPercent"] == 150 and settings["pendingProductionMultiplier"] == 2, settings
    baseline = inventory_item_count(machine_status_at(client, at, class_name)["outputInventory"], output["item"])
    deadline = time.monotonic() + 60
    while True:
        state = machine_status_at(client, at, class_name)
        produced = inventory_item_count(state["outputInventory"], output["item"]) - baseline
        if state["clockPercent"] == 150 and state["productionMultiplier"] == 2 and produced >= 2 * output["count"]:
            break
        assert time.monotonic() < deadline, state
        time.sleep(1)

    power = client.call("power_check", {"near_x": at["x"], "near_y": at["y"], "radius_m": 2})
    actual = next(p["actual"] for p in power["powerConsumers"] if p["owner"] == class_name)
    assert state["productivity"] > 0 and actual > normal_mw, (state, power)
    evidence = client.save_capture("overclock_and_somersloop", {
        "mode": "perspective", "x": at["x"] - 8, "y": at["y"] - 10, "z": at["z"] + 6, "yaw": 52, "pitch": -23,
    })
    paused = client.call("configure_machine", {**at, "standby": True})
    assert paused["standby"] is True, paused
    return f"150% clock, 2× output; {produced} {output['item']} produced; {normal_mw:.2f} to {actual:.2f} MW", evidence


def pipe_between(client: McpClient, source: dict[str, Any], destination: dict[str, Any]) -> dict[str, Any]:
    result = client.call("build_pipe", {
        **{f"from_{axis}": source[axis] for axis in ("x", "y", "z")},
        **{f"to_{axis}": destination[axis] for axis in ("x", "y", "z")},
        "radius_m": 0.75,
    })
    assert "built" in result or result.get("alreadyConnected") is True, result
    return result


def scenario_pipes_and_water_coal_power(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    # This shelf has enough depth for an extractor and room for a shared platform.
    site = client.call("get_water_sites", {
        "near_x": -1258.8, "near_y": 2245.6, "near_z": -31.1, "limit": 1,
    })["sites"][0]
    assert site["distance_m"] < 2, site
    client.call("teleport_player", {"x": -1283, "y": 2204, "z": -9.5})
    time.sleep(2)
    extractor = build_with_recipe_cost(client, "Water Extractor", site["x"], site["y"], site["z"])

    ox, oy, oz = -1276.0, 2204.0, -15.5
    build_platform(client, ox, oy, oz, 5, 3)
    buffer = build_with_recipe_cost(client, "Fluid Buffer", ox + 16, oy + 16, oz + 0.6)
    coal = build_with_recipe_cost(client, "Coal-Powered Generator", ox + 24, oy + 8, oz + 0.6)
    area = {"near_x": ox + 16, "near_y": oy + 21, "near_z": oz, "radius_m": 55}

    def read_pipes() -> list[dict[str, Any]]:
        return client.call("get_pipe_status", area)["buildables"]

    def pipe_actor(state: list[dict[str, Any]], built: dict[str, Any]) -> dict[str, Any]:
        return next(b for b in state if b["class"] == built["built"])

    state = read_pipes()
    source = next(p for p in pipe_actor(state, extractor)["ports"] if p["type"] == "out")
    tank_ports = pipe_actor(state, buffer)["ports"]
    tank_in = max(tank_ports, key=lambda p: p["y"])
    tank_out = min(tank_ports, key=lambda p: p["y"])
    coal_in = next(p for p in pipe_actor(state, coal)["ports"] if p["type"] == "in")
    ensure_items(client, [{"item": "Copper Sheet", "count": 100}])
    pipe_between(client, source, tank_in)
    junction = build_with_recipe_cost(client, "Pipeline Junction", -1259.3, 2236, -16)
    pump = build_with_recipe_cost(client, "Pipeline Pump Mk.1", -1259.3, 2228, -16)
    pipe_between(client, tank_out, coal_in)

    store_y = oy + 26
    storage = build_with_recipe_cost(client, "Storage Container", ox, store_y, ground_z(client, ox, store_y) + 0.2)
    biomass = next(
        r for r in client.call("list_recipes", {"item": "Biomass Burner"})["items"]
        if r["recipe"] == "Recipe_GeneratorBiomass_Automated_C"
    )
    ensure_items(client, biomass["ingredients"])
    burner = build_with_recipe_cost(client, "Desc_GeneratorBiomass_Automated_C", ox, oy + 8, oz + 0.6)
    pole = build_with_recipe_cost(client, "Power Pole Mk.1", ox + 8, oy + 6, oz + 0.6)
    fueled = client.call("give_item", {
        "item": "Solid Biofuel", "count": 100, **{f"storage_{k}": v for k, v in burner["at"].items()},
    })
    assert fueled["target"] == burner["built"] and fueled["added"] == 100, fueled

    machines = {m["class"]: m for m in client.call("get_machine_status", area)["machines"]}
    belt_out = next(p for p in machines[storage["built"]]["connections"] if p["dir"] == "out")
    belt_in = next(p for p in machines[coal["built"]]["connections"] if p["dir"] == "in")
    ensure_items(client, [{"item": "Iron Plate", "count": 150}, {"item": "Cable", "count": 100}])
    belt = client.call("build_belt", {
        **{f"from_{k}": belt_out[f"c{k}"] for k in ("x", "y", "z")},
        **{f"to_{k}": belt_in[f"c{k}"] for k in ("x", "y", "z")},
        "query": "Conveyor Belt Mk.1",
        "radius_m": 1,
    })
    assert belt["to"]["class"] == coal["built"], belt
    delivered = client.call("give_item", {
        "item": "Coal", "count": 100, **{f"storage_{k}": v for k, v in storage["at"].items()},
    })
    assert delivered["target"] == storage["built"] and delivered["added"] == 100, delivered

    for actor in (burner, extractor, pump, coal):
        socket = machines[actor["built"]]["powerSockets"][0]
        wire = client.call("wire", {
            **{f"{k}1": v for k, v in pole["at"].items()},
            **{f"{k}2": socket[f"p{k}"] for k in ("x", "y", "z")},
            "r1": 8, "r2": 1,
        })
        assert wire["sameCircuit"] and wire["b"]["class"] == actor["built"], wire

    deadline = time.monotonic() + 120
    while True:
        state = read_pipes()
        coal_status = machine_status_at(client, coal["at"], coal["built"])
        tank = pipe_actor(state, buffer)
        power = client.call("power_check", {"near_x": area["near_x"], "near_y": area["near_y"], "radius_m": 55})
        output_mw = next(g["activeProduction"] for g in power["generators"] if g["class"] == coal["built"])
        if coal_status["isProducing"] and tank["contentM3"] > 0 and output_mw >= 75:
            break
        assert time.monotonic() < deadline, (coal_status, state)
        time.sleep(2)

    assert machine_status_at(client, extractor["at"], extractor["built"])["hasPower"]
    assert machine_status_at(client, pump["at"], pump["built"])["hasPower"]
    lift = pipe_actor(state, pump)["headLiftM"]
    flow = max(abs(b.get("flowM3PerMinute", 0)) for b in state if b["class"] == "Build_Pipeline_C")
    assert output_mw >= 75 and lift > 0 and flow > 0, (output_mw, lift, flow)
    assert pipe_actor(state, coal)["ports"][0]["fluid"] == "Water", state
    assert sum(p["connected"] for p in pipe_actor(state, junction)["ports"]) >= 2, state
    ev = client.save_capture("pipes_and_water_coal_power", {
        "mode": "perspective", "x": -1293, "y": 2249, "z": 2, "yaw": -35, "pitch": -20,
    })
    return f"Coal generated {output_mw:.0f} MW; flow={flow:.1f} m³/min; head lift={lift:.1f} m", ev


def scenario_oil_refinery_packager_fuel_power(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    client.call("unlock_schematic", {"tier": 6})
    pos = ctx["player_pos"]
    nodes = client.call("get_resource_nodes", {"resource": "Crude Oil", "limit": 2000})["nodes"]
    oil = min(
        (node for node in nodes if not node["isDeposit"]),
        key=lambda node: math.hypot(node["x"] - pos["x"], node["y"] - pos["y"]),
    )
    x, y, z = (oil[k] for k in ("x", "y", "z"))
    client.call("teleport_player", {"x": x + 18, "y": y + 12, "z": z + 8})
    time.sleep(3)
    extractor = build_with_recipe_cost(client, "Oil Extractor", x, y, z, allow_synthetic_node_placement=True)
    source_world = client.call("get_pipe_status", {"near_x": x, "near_y": y, "near_z": z, "radius_m": 6})
    source = next(p for a in source_world["buildables"] if a["class"] == extractor["built"] for p in a["ports"])
    sx, sy, sz = (source[k] for k in ("x", "y", "z"))
    dx, dy = sx - x, sy - y
    if abs(dx) > abs(dy):
        dx, dy = math.copysign(1, dx), 0
    else:
        dx, dy = 0, math.copysign(1, dy)
    yaw = math.degrees(math.atan2(-dx, dy))

    def point(along: float, across: float) -> tuple[float, float]:
        return sx + along * dx + across * dy, sy + along * dy - across * dx

    height_samples = [ground_z(client, *point(u, v)) for u in (20, 44, 68, 92) for v in (-24, 0, 24)]
    plane = max(sz, min(max(height_samples), sz + 5)) + 1.5
    corners = [point(u, v) for u in (18, 106) for v in (-32, 32)]
    left = math.floor(min(p[0] for p in corners) / 8) * 8 + 4
    right = math.floor(max(p[0] for p in corners) / 8) * 8 + 4
    bottom = math.floor(min(p[1] for p in corners) / 8) * 8 + 4
    top = math.floor(max(p[1] for p in corners) / 8) * 8 + 4
    nx, ny = round((right - left) / 8) + 1, round((top - bottom) / 8) + 1
    build_platform(client, left, bottom, plane, nx, ny)

    raw = build_with_recipe_cost(client, "Refinery", *point(29, 0), plane + 0.6, yaw=yaw)
    residual = build_with_recipe_cost(client, "Refinery", *point(56, 0), plane + 0.6, yaw=yaw)
    packager = build_with_recipe_cost(client, "Packager", *point(84, 19), plane + 0.6, yaw=yaw)
    generator = build_with_recipe_cost(client, "Fuel-Powered Generator", *point(95, 0), plane + 0.6, yaw=yaw)
    for actor, recipe in [(raw, "Recipe_Plastic_C"), (residual, "Recipe_ResidualFuel_C"), (packager, "Recipe_UnpackageFuel_C")]:
        selection = client.call("set_recipe", {**actor["at"], "recipe": recipe})
        assert selection["recipe"] == recipe, selection

    def pipe_ports(built: dict[str, Any], direction: str) -> list[dict[str, Any]]:
        at = built["at"]
        area = {f"near_{k}": v for k, v in at.items()}
        nearby = client.call("get_pipe_status", {**area, "radius_m": 1})["buildables"]
        actor = next(a for a in nearby if a["class"] == built["built"])
        return [p for p in actor["ports"] if p["type"] == direction or p["type"] == "any"]

    ensure_items(client, [{"item": "Copper Sheet", "count": 160}])
    pipe_between(client, source, pipe_ports(raw, "in")[0])
    pipe_between(client, pipe_ports(raw, "out")[0], pipe_ports(residual, "in")[0])
    pipe_between(client, pipe_ports(residual, "out")[0], pipe_ports(generator, "in")[0])

    storage = build_with_recipe_cost(client, "Storage Container", *point(73, 31.5), plane + 0.6)
    storage_status = machine_status_at(client, storage["at"], storage["built"])
    packager_status = machine_status_at(client, packager["at"], packager["built"])
    belt_out = next(p for p in storage_status["connections"] if p["dir"] == "out")
    belt_in = next(p for p in packager_status["connections"] if p["dir"] == "in")
    ensure_items(client, [{"item": "Iron Plate", "count": 100}])
    belt = client.call("build_belt", {
        **{f"from_{k}": belt_out[f"c{k}"] for k in ("x", "y", "z")},
        **{f"to_{k}": belt_in[f"c{k}"] for k in ("x", "y", "z")},
        "radius_m": 1, "query": "Conveyor Belt Mk.1",
    })
    assert belt["to"]["class"] == packager["built"], belt
    fed = client.call("give_item", {
        "item": "Packaged Fuel", "count": 8, **{f"storage_{k}": v for k, v in storage["at"].items()},
    })
    assert fed["target"] == storage["built"] and fed["added"] == 8, fed
    biomass = next(
        r for r in client.call("list_recipes", {"item": "Biomass Burner"})["items"]
        if r["recipe"] == "Recipe_GeneratorBiomass_Automated_C"
    )
    burners = []
    for along in (25, 44, 63, 82):
        ensure_items(client, biomass["ingredients"])
        burner = build_with_recipe_cost(client, "Desc_GeneratorBiomass_Automated_C", *point(along, -24), plane + 0.6)
        filled = client.call("give_item", {
            "item": "Solid Biofuel", "count": 100, **{f"storage_{k}": v for k, v in burner["at"].items()},
        })
        assert filled["target"] == burner["built"] and filled["added"] == 100, filled
        burners.append(burner)
    pole = build_with_recipe_cost(client, "Power Pole Mk.3", *point(51, -14), plane + 0.6)
    pole_pick = {**pole["at"], "z": pole["at"]["z"] + 10}
    ensure_items(client, [{"item": "Cable", "count": 200}])
    for actor in [*burners, extractor, raw, residual, packager, generator]:
        socket = machine_status_at(client, actor["at"], actor["built"])["powerSockets"][0]
        wire = client.call("wire", {
            **{f"{k}1": v for k, v in pole_pick.items()},
            **{f"{k}2": socket[f"p{k}"] for k in ("x", "y", "z")},
            "r1": 8, "r2": 1,
        })
        assert wire["sameCircuit"] and wire["a"]["class"] == pole["built"] and wire["b"]["class"] == actor["built"], wire
    fuse = client.call("reset_power_fuse", {**pole_pick, "radius_m": 3})
    assert not fuse["isTripped"], fuse

    power_area = {"near_x": generator["at"]["x"], "near_y": generator["at"]["y"], "radius_m": 5}
    deadline = time.monotonic() + 220
    while True:
        plastic = machine_status_at(client, raw["at"], raw["built"])
        unpacked = machine_status_at(client, packager["at"], packager["built"])
        plastic_count = inventory_item_count(plastic["outputInventory"], "Plastic")
        cans = inventory_item_count(unpacked["outputInventory"], "Empty Canister")
        fuel = inventory_item_count(unpacked["outputInventory"], "Fuel")
        power = client.call("power_check", power_area)
        output_mw = next(g["activeProduction"] for g in power["generators"] if g["class"] == generator["built"])
        if plastic_count and cans and fuel and output_mw > 0:
            break
        assert time.monotonic() < deadline, (plastic, unpacked, power)
        time.sleep(2)
    for actor, fluid in [(raw, "Crude Oil"), (residual, "Heavy Oil Residue"), (generator, "Fuel")]:
        assert pipe_ports(actor, "in")[0].get("fluid") == fluid, (fluid, pipe_ports(actor, "in"))
    cx, cy = point(57, 0)
    evidence = client.save_capture("oil_refinery_packager_fuel_power", {
        "mode": "top_down", "x": cx, "y": cy, "z": plane, "span_m": 180, "height_m": 90,
    })
    return f"Crude Oil to Plastic and Heavy Oil Residue; unpackaged {cans} Fuel canisters; generated {output_mw:.0f} MW", evidence


def hub_catalogue(client: McpClient) -> dict[str, dict[str, Any]]:
    catalogue = {}
    for kind in ("tutorial", "milestone"):
        result = client.call("list_schematics", {"type": kind, "limit": 500})
        assert result["returned"] == result["totalMatched"] > 0, result
        catalogue.update((item["class"], item) for item in result["schematics"])
    return catalogue


def scenario_all_hub_tiers_0_to_9(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    catalogue = hub_catalogue(client)
    assert {item["tier"] for item in catalogue.values()} == set(range(10)), catalogue
    for schematic, item in catalogue.items():
        if item["purchased"]:
            continue
        result = client.call("unlock_schematic", {"schematic": schematic})
        assert result["schematicClass"] == schematic and result["purchased"], result
    verified = hub_catalogue(client)
    assert verified.keys() == catalogue.keys(), verified.keys()
    unpurchased = [schematic for schematic, item in verified.items() if not item["purchased"]]
    assert not unpurchased, unpurchased

    hub = client.call("get_progression")["hub"]
    assert hub["tradingPostBuilt"], hub
    x, y, z = (hub["location"][axis] for axis in ("x", "y", "z"))
    evidence = client.save_capture("all_hub_tiers_0_to_9", {
        "mode": "perspective", "x": x - 20, "y": y - 22, "z": z + 17, "yaw": 48, "pitch": -26,
    })
    counts = [sum(item["tier"] == tier for item in verified.values()) for tier in range(10)]
    return f"{len(verified)} purchased schematics; counts for Tiers 0–9: {counts}", evidence


def scenario_space_elevator_phases_1_to_5_and_victory(
    client: McpClient, ctx: dict[str, Any],
) -> tuple[str, str]:
    phase = client.call("get_progression")["phase"]
    assert phase["currentIndex"] == 1 and not phase["isGameCompleted"], phase
    phases = sorted(phase["allPhases"], key=lambda stage: stage["index"])
    assert [stage["index"] for stage in phases] == list(range(8)), phases
    assert [stage["name"] for stage in phases[-2:]] == ["Launch", "Completed"], phases[-2:]
    assert all(stage["costs"] for stage in phases[1:6]), phases

    elevator = client.call("get_space_elevator")
    x, y, z = (elevator["location"][axis] for axis in ("x", "y", "z"))
    client.call("teleport_player", {"x": x - 45, "y": y - 45, "z": z + 8})
    captures = []
    direct_payments = []
    for stage in phases[2:]:
        target = stage["index"]
        before = client.call("get_space_elevator")
        assert before["currentPhaseIndex"] == target - 1, before
        assert before["targetPhaseIndex"] == target and not before["isGameCompleted"], before
        live_cost = {cost["class"]: cost["remaining"] for cost in before["remainingCosts"] if cost["remaining"] > 0}
        assert live_cost == {cost["class"]: cost["count"] for cost in stage["costs"]}, before
        if live_cost:
            payment = client.call("submit_space_elevator", {
                "from_player_inventory": False,
                "launch": False,
                # Even fully paid delivery phases may not mark the game completed.
                "complete_final": True,
            })
            assert payment["paidTotal"] == sum(live_cost.values()), payment
            assert payment["phaseAfter"] == target - 1 and not payment["isGameCompleted"], payment
            assert not payment["launched"] and all(
                cost["remaining"] == 0 for cost in payment["remainingCosts"]
            ), payment
            direct_payments.append(payment["paidTotal"])
        launch = client.call("submit_space_elevator", {"pay_remaining": False, "launch": True})
        assert launch["paidTotal"] == 0 and launch["launched"], launch
        deadline = time.monotonic() + 45
        while True:
            current = client.call("get_space_elevator")
            if current["currentPhaseIndex"] == target:
                break
            assert time.monotonic() < deadline, current
            time.sleep(2)
        if target == phases[-2]["index"]:
            assert not current["isGameCompleted"], current
            captures.append(client.save_capture("project_assembly_launch", {
                "mode": "perspective", "x": x - 54, "y": y - 59, "z": z + 27, "yaw": 48, "pitch": -12,
            }))

    assert current["isLastPhaseReached"] and current["isFullyUpgraded"], current
    completion = "native completion flag"
    if not current["isGameCompleted"]:
        completed = client.call("submit_space_elevator", {
            "pay_remaining": False, "launch": False, "complete_final": True,
        })
        assert completed["phaseAfter"] == phases[-1]["index"] and completed["isGameCompleted"], completed
        completion = "terminal completion action"
    final = client.call("get_progression")["phase"]
    assert final["currentName"] == phases[-1]["name"] and final["isGameCompleted"], final
    captures.append(client.save_capture("space_elevator_phases_1_to_5_and_victory", {
        "mode": "perspective", "x": x - 54, "y": y - 59, "z": z + 27, "yaw": 48, "pitch": -12,
    }))
    return (
        f"Phases 1–5 and Launch reached Completed; later phase payments {direct_payments}; {completion}",
        ", ".join(captures),
    )


def scenario_resource_well_and_blender(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    client.call("unlock_schematic", {"tier": 8})
    wells = client.call("get_resource_wells", {"resource": "Nitrogen Gas"})["wells"]
    assert wells, "No Nitrogen Gas resource wells were found"
    well = min(wells, key=lambda row: math.hypot(row["x"] + 1450, row["y"] - 1220))
    assert math.hypot(well["x"] + 1450, well["y"] - 1220) < 100 and not well["occupied"], well
    x, y, z = (well[k] for k in ("x", "y", "z"))
    client.call("teleport_player", {"x": x - 12, "y": y - 12, "z": z + 6})
    time.sleep(2)
    pressurizer = build_with_recipe_cost(
        client, "Resource Well Pressurizer", x, y, z, allow_synthetic_node_placement=True,
    )
    assert pressurizer["nodeSnap"], pressurizer

    # Use the southwestern edge of the well to keep the production platform clear of other satellites.
    satellite = min(
        well["satellites"],
        key=lambda row: math.hypot(row["x"] + 1476, row["y"] - 1257),
    )
    sx, sy = satellite["x"], satellite["y"]
    ox, oy, _ = find_clear_flat_origin(client, sx - 54, sy + 8)
    plane = max(satellite["z"], z, *(ground_z(client, ox + i * 8, oy + j * 8)
                for i in range(8) for j in range(5))) + 2.5
    build_platform(client, ox, oy, plane, 8, 5)

    def place(name: str, dx: float, dy: float, **options: Any) -> dict[str, Any]:
        return build_with_recipe_cost(client, name, ox + dx, oy + dy, plane + 0.6, **options)

    poles = [place("Power Pole Mk.3", offset, 0) for offset in (10, 48)]
    pole_positions = [{**pole["at"], "z": pole["at"]["z"] + 10} for pole in poles]

    def link(start: dict[str, float], end: dict[str, float], r1: int = 3, r2: int = 2) -> None:
        result = client.call("wire", {
            **{f"{k}1": val for k, val in start.items()}, **{f"{k}2": val for k, val in end.items()},
            "r1": r1, "r2": r2,
        })
        assert result.get("sameCircuit") or result.get("alreadyConnected"), result

    def connect(actor: dict[str, Any], pole_index: int) -> None:
        status = machine_status_at(client, actor["at"], actor["built"])
        socket = status["powerSockets"][0]
        link(pole_positions[pole_index], {axis: socket[f"p{axis}"] for axis in ("x", "y", "z")})

    def load_storage(actor: dict[str, Any], item: str, count: int) -> None:
        result = client.call("give_item", {"item": item, "count": count, **{
            f"storage_{key}": value for key, value in actor["at"].items()
        }})
        assert result["added"] == count and result["target"] == actor["built"], result

    ensure_items(client, [{"item": "Cable", "count": 120}])
    link(*pole_positions, r2=3)
    recipes = client.call("list_recipes", {"item": "Biomass Burner"})["items"]
    bio = next(row for row in recipes if row["recipe"] == "Recipe_GeneratorBiomass_Automated_C")
    for ix in range(10):
        ensure_items(client, bio["ingredients"])
        burner = place("Desc_GeneratorBiomass_Automated_C", 4 + (ix % 5) * 11, 12 + (ix // 5) * 8)
        load_storage(burner, "Solid Biofuel", 100)
        connect(burner, int(ix % 5 >= 2))
    connect(pressurizer, 1)
    fuse = client.call("reset_power_fuse", {**pole_positions[1], "radius_m": 3})
    assert not fuse["isTripped"], fuse

    deadline = time.monotonic() + 100
    while True:
        status = next(row for row in client.call("get_resource_wells", {"resource": "Nitrogen Gas"})["wells"]
                      if row["id"] == well["id"])
        if all(row["active"] for row in status["satellites"]):
            break
        assert time.monotonic() < deadline, status
        time.sleep(2)

    extractor = build_with_recipe_cost(
        client, "Resource Well Extractor", sx, sy, satellite["z"], allow_synthetic_node_placement=True,
    )
    assert extractor["nodeSnap"], extractor
    blender = place("Blender", 35, 37, yaw=180, flat_z=plane + 0.51)
    packager = place("Packager", 10, 33)
    for actor, recipe in ((blender, "Recipe_NitricAcid_C"), (packager, "Recipe_UnpackageWater_C")):
        result = client.call("set_recipe", {**actor["at"], "recipe": recipe})
        assert result["recipe"] == recipe, result
    connect(blender, 1)
    connect(packager, 0)

    for actor, item, count in ((blender, "Iron Plate", 10), (packager, "Packaged Water", 30)):
        ensure_items(client, [{"item": item, "count": count}])
        added = client.call("transfer_machine_item", {**actor["at"], "slot": "input", "item": item, "count": count})
        assert added["moved"] == count, added

    def ports(actor: dict[str, Any], direction: str) -> list[dict[str, Any]]:
        args = {f"near_{axis}": val for axis, val in actor["at"].items()}
        nearby = client.call("get_pipe_status", {**args, "radius_m": 2})["buildables"]
        row = next(row for row in nearby if row["class"] == actor["built"])
        return [port for port in row["ports"] if port["type"] == direction]

    inputs = sorted(ports(blender, "in"), key=lambda port: port["name"])
    assert len(inputs) == 2, inputs
    ensure_items(client, [{"item": "Copper Sheet", "count": 120}])
    pipe_between(client, ports(extractor, "out")[0], inputs[0])
    pipe_between(client, ports(packager, "out")[0], inputs[1])
    deadline = time.monotonic() + 180
    while True:
        machine = machine_status_at(client, blender["at"], blender["built"])
        produced = inventory_item_count(machine["outputInventory"], "Nitric Acid")
        fluids = {port.get("fluid") for port in ports(blender, "in")}
        if produced > 0 and fluids == {"Nitrogen Gas", "Water"}:
            break
        assert time.monotonic() < deadline, (machine, fluids)
        time.sleep(2)
    evidence = client.save_capture("resource_well_and_blender", {
        "mode": "perspective", "x": ox - 22, "y": oy + 75, "z": plane + 44, "yaw": -35, "pitch": -23,
    })
    return f"{len(status['satellites'])} satellites activated; piped Nitrogen Gas and Water; produced {produced / 1000:g} m³ Nitric Acid", evidence


def scenario_drop_pods_and_hard_drives(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    client.call("unlock_schematic", {"tier": 8})
    pos = ctx["player_pos"]
    client.call("teleport_player", {"x": pos["x"], "y": pos["y"], "z": pos["z"] + 3})
    time.sleep(2)
    pods = client.call("get_drop_pods", {"radius_m": 2000, "limit": 200})["pods"]
    eligible = [
        pod for pod in pods if not pod["opened"] and pod.get("costType") in {"none", "item"}
    ]
    assert eligible, pods
    pod = eligible[0]
    x, y, z = (pod[axis] for axis in ("x", "y", "z"))
    client.call("teleport_player", {"x": x - 6, "y": y, "z": z + 3})
    time.sleep(2)
    cost_item = pod.get("costItem")
    if cost_item:
        ensure_items(client, [{"item": cost_item, "count": pod["costCount"]}])
    before = inv_counts(client)
    opened = client.call("open_drop_pod", {"id": pod["id"]})
    after = inv_counts(client)
    assert opened["openedNow"] and opened["looted"] and opened["lootMoved"] == 1, opened
    assert after.get("Hard Drive", 0) == before.get("Hard Drive", 0) + 1, (before, after)
    if cost_item:
        assert before[cost_item] - after.get(cost_item, 0) == pod["costCount"], (pod, before, after)
    repeated = client.call("open_drop_pod", {"id": pod["id"]})
    assert not repeated["openedNow"] and repeated["lootMoved"] == 0, repeated
    ev = client.save_capture("drop_pods_and_hard_drives", {
        "mode": "perspective", "x": x - 13, "y": y - 15, "z": z + 10, "yaw": 50, "pitch": -27,
    })

    status = client.call("get_mam_status", {"include_nodes": False})
    known = {drive["hardDriveId"] for drive in status["unclaimedHardDrives"]}
    research = client.call("list_schematics", {"type": "hard_drive"})["schematics"]
    analysis = next(row for row in research if row["cost"] and row["cost"][0]["item"] == "Hard Drive")
    started = client.call("start_mam_research", {"schematic": analysis["class"]})
    assert started["isResearching"] and started["timeLeft"] > 0, started
    assert inv_counts(client).get("Hard Drive", 0) == after["Hard Drive"] - 1
    claimed = client.call("claim_mam_research", {"schematic": analysis["class"], "finish_now": True})
    assert claimed["finishedEarly"] and claimed["unclaimedHardDrivesCount"] == len(known) + 1, claimed

    def drive_state() -> dict[str, Any]:
        status = client.call("get_mam_status", {"include_nodes": False})
        drives = [drive for drive in status["unclaimedHardDrives"] if drive["hardDriveId"] not in known]
        assert len(drives) == 1 and drives[0]["hardDriveId"] >= 0, status
        return drives[0]

    drive = drive_state()
    assert drive["hasReroll"] and drive["canReroll"] and len(drive["schematics"]) >= 1, drive
    drive_id = drive["hardDriveId"]
    previous = {offer["class"] for offer in drive["schematics"]}
    rerolled = client.call("choose_hard_drive_reward", {"hard_drive_id": drive_id, "reroll": True})
    assert rerolled["rerollRequested"], rerolled
    deadline = time.monotonic() + 10
    while True:
        drive = drive_state()
        if not drive["hasReroll"]:
            break
        assert time.monotonic() < deadline, drive
        time.sleep(0.5)
    assert previous != {offer["class"] for offer in drive["schematics"]}, drive
    options = []
    for offer in drive["schematics"]:
        exact = client.call("list_schematics", {
            "type": "alternate", "query": offer["class"], "include_unlocks": True,
        })["schematics"]
        assert len(exact) == 1, exact
        recipes = [unlock["recipe"] for unlock in exact[0]["unlocks"] if unlock["products"]]
        if recipes:
            options.append((offer["class"], recipes[0]))
    assert options, drive
    chosen, recipe = options[0]
    reward = client.call("choose_hard_drive_reward", {"hard_drive_id": drive_id, "schematic": chosen})
    assert reward["purchased"] and reward["schematic"] == chosen, reward
    check = client.call("get_mam_status", {"include_nodes": False})
    assert drive_id not in {drive["hardDriveId"] for drive in check["unclaimedHardDrives"]}, check

    ox, oy, oz = find_clear_flat_origin(client, pos["x"] + 25, pos["y"] + 180)
    client.call("teleport_player", {"x": ox - 15, "y": oy - 15, "z": oz + 6})
    time.sleep(2)
    build_platform(client, ox, oy, oz, 10, 5)
    sites = (
        ("Manufacturer", 8, 8), ("Assembler", 30, 8), ("Constructor", 44, 8), ("Smelter", 56, 8),
        ("Foundry", 68, 8), ("Refinery", 8, 25), ("Blender", 30, 25), ("Packager", 52, 25),
    )
    for name, dx, dy in sites:
        build = build_with_recipe_cost(client, name, ox + dx, oy + dy, oz + 0.6)
        picked = client.call("set_recipe", {**build["at"], "recipe": recipe, "radius_m": 2}, allow_error=True)
        if picked.get("recipe") == recipe:
            break
    else:
        raise McpError(f"No production machine accepted the unlocked recipe {recipe}")
    return f"Crash site opened and looted; MAM rerolled and claimed {chosen}; selected on {name}", ev


def scenario_all_mam_trees(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    original = client.call("get_mam_status")["trees"]
    repeatable = [tree for tree in original if not tree["isEventTree"] and not tree["nodes"]]
    normal = [tree for tree in original if not tree["isEventTree"] and tree["nodes"]]
    assert normal and {tree["class"] for tree in repeatable} == {"BPD_ResearchTree_HardDrive_C"}, original
    for tree in normal:
        result = client.call("unlock_mam_tree", {"tree": tree["class"], "unlock_all_nodes": True})
        assert result["unlockedTrees"] == [tree["class"]], result

    current = client.call("get_mam_status")["trees"]
    by_class = {tree["class"]: tree for tree in current}
    for before in original:
        after = by_class[before["class"]]
        if before["isEventTree"]:
            assert before["isUnlocked"] == after["isUnlocked"], after
            assert [node["purchased"] for node in before["nodes"]] == [node["purchased"] for node in after["nodes"]], after
        elif before["nodes"]:
            assert after["isUnlocked"] and after["isFullyResearched"], after
            assert all(node["purchased"] for node in after["nodes"]), after
    ox, oy, oz = ctx["platform_origin"]
    ev = client.save_capture("all_mam_trees", {
        "mode": "perspective", "x": ox + 13, "y": oy - 13, "z": oz + 14, "yaw": 95, "pitch": -22,
    })
    total = sum(tree["nodeCount"] for tree in normal)
    return f"{total} schematics purchased across {len(normal)} non-event trees; Hard Drives verified separately", ev


def scenario_drones_e2e(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    client.call("unlock_schematic", {"tier": 8})
    recipe = next(row for row in client.call("list_recipes", {"item": "Biomass Burner"})["items"]
                  if row["recipe"] == "Recipe_GeneratorBiomass_Automated_C")
    ensure_items(client, [{"item": "Cable", "count": 150}])
    pos = ctx["player_pos"]
    ports = []
    for offset in (170, 300):
        ox, oy, _ = find_clear_flat_origin(client, pos["x"] + offset, pos["y"] + 155)
        ground = [ground_z(client, ox + dx, oy + dy) for dx in (0, 16, 32, 48) for dy in (0, 16, 32)]
        oz = max(ground) + 2.5
        client.call("teleport_player", {"x": ox - 12, "y": oy - 12, "z": oz + 10})
        time.sleep(2)
        build_platform(client, ox, oy, oz, 7, 5)
        port = build_with_recipe_cost(client, "Drone Port", ox + 14, oy + 16, oz + 0.6)
        ports.append(port)
        pole = build_with_recipe_cost(client, "Power Pole Mk.3", ox + 33, oy + 16, oz + 0.6)
        pole_pick = {**pole["at"], "z": pole["at"]["z"] + 10}
        powered = [port]
        for row in range(2):
            for col in range(2):
                ensure_items(client, recipe["ingredients"])
                burner = build_with_recipe_cost(
                    client, "Desc_GeneratorBiomass_Automated_C", ox + 36 + col * 10, oy + 5 + row * 22, oz + 0.6,
                )
                fueled = client.call("give_item", {
                    "item": "Solid Biofuel", "count": 100,
                    **{f"storage_{axis}": value for axis, value in burner["at"].items()},
                })
                assert fueled["target"] == burner["built"] and fueled["added"] == 100, fueled
                powered.append(burner)
        for machine in powered:
            socket = machine_status_at(client, machine["at"], machine["built"])["powerSockets"][0]
            result = client.call("wire", {
                **{f"{axis}1": value for axis, value in pole_pick.items()},
                **{f"{axis}2": socket[f"p{axis}"] for axis in ("x", "y", "z")}, "r1": 4, "r2": 1,
            })
            assert result["sameCircuit"] and result["b"]["class"] == machine["built"], result
        fuse = client.call("reset_power_fuse", {**pole_pick, "radius_m": 4})
        assert not fuse["isTripped"], fuse

    source, dest = (port["at"] for port in ports)
    source_info = client.call("get_drone_port", source)
    dest_info = client.call("get_drone_port", dest)
    assert source_info["id"] and dest_info["id"] and source_info["id"] != dest_info["id"], (source_info, dest_info)
    assert not source_info["hasDrone"] and not dest_info["incoming"], (source_info, dest_info)
    pad = source_info["pad"]
    client.call("teleport_player", {"x": pad["x"] - 15, "y": pad["y"] - 15, "z": pad["z"] + 6})
    time.sleep(2)
    drone = build_with_recipe_cost(client, "Drone", **pad)
    assert drone["built"] != ports[0]["built"] and client.call("get_drone_port", source)["hasDrone"], drone
    paired = client.call("pair_drone_ports", {
        **{f"from_{axis}": value for axis, value in source.items()},
        **{f"to_{axis}": value for axis, value in dest.items()},
    })
    assert paired["destinationId"] == dest_info["id"], paired
    for slot, item, amount in (("cargo", "Quickwire", 40), ("fuel", "Packaged Fuel", 20)):
        ensure_items(client, [{"item": item, "count": amount}])
        stock = client.call("stock_drone_port", {**source, "slot": slot, "item": item, "count": amount})
        assert stock["moved"] == amount, stock

    deadline = time.monotonic() + 210
    in_flight = None
    while True:
        state = client.call("get_drone_port", source)
        received = client.call("get_drone_port", dest)
        if state["droneStatus"] in {"Takeoff", "En Route", "Docking"} and in_flight is None:
            at = state["droneLocation"]
            in_flight = client.save_capture("drone_in_flight", {
                "mode": "perspective", "x": at["x"] - 25, "y": at["y"] - 30,
                "z": at["z"] + 15, "yaw": 50, "pitch": -19,
            })
        supplied = inventory_item_count(state["fuel"], "Packaged Fuel")
        arrived = inventory_item_count(received["incoming"], "Quickwire")
        if arrived == 40 and supplied < 20 and in_flight:
            break
        assert time.monotonic() < deadline, (state, received)
        time.sleep(1)

    dock = received["pad"]
    evidence = client.save_capture("drones_e2e", {
        "mode": "perspective", "x": dock["x"] - 32, "y": dock["y"] - 36,
        "z": dock["z"] + 21, "yaw": 48, "pitch": -22,
    })
    return f"Drone flew between paired powered ports and delivered {arrived} Quickwire; consumed {20 - supplied} fuel", f"{in_flight}, {evidence}"


def fluid_ports(client: McpClient, actor: dict[str, Any], direction: str) -> list[dict[str, Any]]:
    area = {f"near_{axis}": value for axis, value in actor["at"].items()}
    nearby = client.call("get_pipe_status", {**area, "radius_m": 2})["buildables"]
    row = next(entry for entry in nearby if entry["class"] == actor["built"])
    return [port for port in row["ports"] if port["type"] == direction]


def connect_to_pole(client: McpClient, pole: dict[str, Any], actor: dict[str, Any]) -> None:
    socket = machine_status_at(client, actor["at"], actor["built"])["powerSockets"][0]
    start = {**pole["at"], "z": pole["at"]["z"] + 10}
    result = client.call("wire", {
        **{f"{axis}1": value for axis, value in start.items()},
        **{f"{axis}2": socket[f"p{axis}"] for axis in ("x", "y", "z")}, "r1": 5, "r2": 1,
    })
    assert result.get("sameCircuit") and result["b"]["class"] == actor["built"], result


def scenario_nuclear_power(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    client.call("unlock_schematic", {"tier": 8})
    assert client.call("unlock_schematic", {"schematic": "Research_PowerSlugs_2_C"})["purchased"]
    x, y = -1258.8, 2286.6
    site = client.call("get_water_sites", {"near_x": x, "near_y": y, "near_z": -31.1, "limit": 1})["sites"][0]
    assert site["distance_m"] < 2, site
    ox, oy, oz = -1244.0, 2228.0, -15.5
    client.call("teleport_player", {"x": ox + 10, "y": oy + 3, "z": oz + 10})
    time.sleep(2)
    water = build_with_recipe_cost(client, "Water Extractor", site["x"], site["y"], site["z"])
    build_platform(client, ox, oy, oz, 9, 7)
    plant = build_with_recipe_cost(client, "Nuclear Power Plant", ox + 27, oy + 28, oz + 0.6)
    pole = build_with_recipe_cost(client, "Power Pole Mk.3", ox + 50, oy + 8, oz + 0.6)
    ensure_items(client, [{"item": "Cable", "count": 150}, {"item": "Copper Sheet", "count": 140}])

    supply, demand = fluid_ports(client, water, "out")[0], fluid_ports(client, plant, "in")[0]
    pipe_between(client, supply, demand)
    location = {axis: (supply[axis] + demand[axis]) / 2 for axis in ("x", "y", "z")}
    pump = build_with_recipe_cost(client, "Pipeline Pump Mk.1", **location)
    assert any(port["connected"] for port in fluid_ports(client, pump, "out")), pump

    solid = machine_status_at(client, plant["at"], plant["built"])["connections"]
    load = next(port for port in solid if port["dir"] == "in")
    waste = next(port for port in solid if port["dir"] == "out")
    feeder = build_with_recipe_cost(client, "Storage Container", load["cx"], load["cy"] - 16, oz + 0.6)
    receiver = build_with_recipe_cost(client, "Storage Container", waste["cx"], waste["cy"] + 16, oz + 0.6)
    belt_from_container(client, feeder, plant)
    belt_from_container(client, plant, receiver)

    recipe = next(row for row in client.call("list_recipes", {"item": "Biomass Burner"})["items"]
                  if row["recipe"] == "Recipe_GeneratorBiomass_Automated_C")
    burners = []
    for dx, dy in ((43, 8), (55, 8), (43, 20), (55, 20)):
        ensure_items(client, recipe["ingredients"])
        burner = build_with_recipe_cost(client, "Desc_GeneratorBiomass_Automated_C", ox + dx, oy + dy, oz + 0.6)
        filled = client.call("give_item", {"item": "Solid Biofuel", "count": 100, **{
            f"storage_{axis}": value for axis, value in burner["at"].items()
        }})
        assert filled["target"] == burner["built"] and filled["added"] == 100, filled
        burners.append(burner)
    for machine in [*burners, water, pump, plant]:
        connect_to_pole(client, pole, machine)

    ensure_items(client, [{"item": "Power Shard", "count": 3}])
    moved = client.call("transfer_machine_item", {**water["at"], "slot": "potential", "item": "Power Shard", "count": 3})
    assert moved["moved"] == 3, moved
    clock = client.call("configure_machine", {**water["at"], "clock_percent": 250})
    assert clock["pendingClockPercent"] == 250, clock
    filled = client.call("give_item", {"item": "Uranium Fuel Rod", "count": 3, **{
        f"storage_{axis}": value for axis, value in feeder["at"].items()
    }})
    assert filled["target"] == feeder["built"] and filled["added"] == 3, filled
    pole_pick = {**pole["at"], "z": pole["at"]["z"] + 10}
    assert not client.call("reset_power_fuse", {**pole_pick, "radius_m": 5})["isTripped"]
    client.call("teleport_player", {"x": ox + 90, "y": oy - 55, "z": oz + 8})

    deadline = time.monotonic() + 420
    area = {f"near_{axis}": value for axis, value in receiver["at"].items()}
    while True:
        power = client.call("power_check", {"near_x": plant["at"]["x"], "near_y": plant["at"]["y"], "radius_m": 4})
        watts = next(row["activeProduction"] for row in power["generators"] if row["class"] == plant["built"])
        storages = client.call("list_storages", {**area, "radius_m": 2, "include_empty": True})["storages"]
        waste_count = sum(inventory_item_count(storage["items"], "Uranium Waste") for storage in storages)
        if watts >= 2500 and waste_count > 0:
            break
        assert time.monotonic() < deadline, (watts, storages, fluid_ports(client, plant, "in"))
        time.sleep(3)
    assert fluid_ports(client, plant, "in")[0]["fluid"] == "Water"
    ctx["nuclear_power_pole"] = pole
    evidence = client.save_capture("nuclear_power", {
        "mode": "perspective", "x": ox + 72, "y": oy - 42, "z": oz + 46, "yaw": 127, "pitch": -24,
    })
    return f"{watts:.0f} MW generated and {waste_count} Uranium Waste delivered to storage", evidence


def scenario_tier9_quantum_and_portals(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    tier = client.call("list_schematics", {"type": "milestone", "tier": 9})["schematics"]
    assert tier and all(item["purchased"] for item in tier), tier
    tree = client.call("get_mam_status", {"tree": "Alien Technology"})["trees"][0]
    augmentation = next(node for node in tree["nodes"] if node["name"] == "Alien Power Augmenter")
    assert client.call("unlock_schematic", {"schematic": augmentation["schematicClass"]})["purchased"]

    nuclear = ctx["nuclear_power_pole"]
    start = nuclear["at"]
    ox, oy, oz = start["x"] + 75, start["y"] + 48, start["z"] - 0.5
    client.call("teleport_player", {"x": ox - 14, "y": oy - 14, "z": oz + 12})
    time.sleep(2)
    build_platform(client, ox, oy, oz, 12, 8)

    def place(name: str, x: int, y: int, yaw: int = 0) -> dict[str, Any]:
        return build_with_recipe_cost(client, name, ox + x, oy + y, oz + 0.6, yaw=yaw, flat_z=oz + 0.51)

    pole = place("Power Pole Mk.3", 5, 8)
    endpoints = [{**item["at"], "z": item["at"]["z"] + 10} for item in (nuclear, pole)]
    ensure_items(client, [{"item": "Cable", "count": 100}, {"item": "Copper Sheet", "count": 120}])
    joined = client.call("wire", {**{f"{key}{index}": value for index, at in enumerate(endpoints, 1)
                     for key, value in at.items()}, "r1": 4, "r2": 4})
    assert joined["sameCircuit"], joined

    accelerator = place("Particle Accelerator", 25, 19)
    converter = place("Converter", 9, 44)
    encoder = place("Quantum Encoder", 30, 44)
    augmenter = place("Alien Power Augmenter", 64, 40)
    main = place("Main Portal", 48, 12)
    satellite = place("Satellite Portal", 74, 12)
    for actor in (accelerator, converter, encoder, augmenter, main, satellite):
        connect_to_pole(client, pole, actor)
    assert not client.call("reset_power_fuse", {**endpoints[1], "radius_m": 4})["isTripped"]

    for actor, product, recipe_id in (
        (accelerator, "Nuclear Pasta", "Recipe_SpaceElevatorPart_9_C"),
        (converter, "Excited Photonic Matter", "Recipe_QuantumEnergy_C"),
        (encoder, "Neural-Quantum Processor", "Recipe_TemporalProcessor_C"),
    ):
        selected = client.call("set_recipe", {**actor["at"], "recipe": recipe_id})
        assert selected["recipe"] == recipe_id, selected
        recipe = next(row for row in client.call("list_recipes", {"item": product})["items"] if row["recipe"] == recipe_id)
        for item in recipe["ingredients"]:
            if item["item"] == "Excited Photonic Matter":
                continue
            ensure_items(client, [item])
            transfer = client.call("transfer_machine_item", {**actor["at"], "slot": "input", **item})
            assert transfer["moved"] == item["count"], transfer

    pipe_between(client, fluid_ports(client, converter, "out")[0], fluid_ports(client, encoder, "in")[0])
    pair = client.call("link_portals", {**{f"main_{k}": v for k, v in main["at"].items()},
                                      **{f"satellite_{k}": v for k, v in satellite["at"].items()}})
    assert pair["linked"], pair
    repeated = client.call("link_portals", {**{f"main_{k}": v for k, v in main["at"].items()},
                                          **{f"satellite_{k}": v for k, v in satellite["at"].items()}})
    assert repeated["alreadyLinked"] and repeated["linked"], repeated
    deadline = time.monotonic() + 200
    while True:
        pasta = machine_status_at(client, accelerator["at"], accelerator["built"])
        quantum = machine_status_at(client, encoder["at"], encoder["built"])
        boost = client.call("power_check", {"near_x": augmenter["at"]["x"], "near_y": augmenter["at"]["y"], "radius_m": 5})
        production = [row for row in boost["generators"] if row["class"] == augmenter["built"]]
        if (inventory_item_count(pasta["outputInventory"], "Nuclear Pasta") > 0
                and inventory_item_count(quantum["outputInventory"], "Neural-Quantum Processor") > 0
                and any(row["activeProduction"] > 0 for row in production)):
            break
        assert time.monotonic() < deadline, (pasta, quantum, boost)
        time.sleep(3)
    assert fluid_ports(client, encoder, "in")[0]["fluid"] == "Excited Photonic Matter"
    evidence = client.save_capture("tier9_quantum_and_portals", {
        "mode": "perspective", "x": ox - 22, "y": oy - 30, "z": oz + 44, "yaw": 41, "pitch": -23,
    })
    return "Produced Nuclear Pasta and Neural-Quantum Processor; verified the active Augmenter and reciprocal portal link", evidence


def scenario_wheeled_vehicles_e2e(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    client.call("unlock_schematic", {"tier": 5})
    pos = ctx["player_pos"]
    ox, oy, _ = find_clear_flat_origin(client, pos["x"] + 20, pos["y"] + 245)
    terrain = [ground_z(client, ox + dx, oy + dy) for dx in (0, 40, 80, 120) for dy in (0, 24, 48)]
    oz = max(terrain) + 1.5
    client.call("teleport_player", {"x": ox - 14, "y": oy - 12, "z": oz + 5})
    time.sleep(2)
    build_platform(client, ox, oy, oz, 17, 7)
    station_a = build_with_recipe_cost(client, "Truck Station", ox + 22, oy + 20, oz + 0.6)
    station_b = build_with_recipe_cost(
        client, "Truck Station", ox + 103, oy + 31, oz + 0.6, yaw=180, flat_z=oz + 0.51,
    )
    a_at, b_at = station_a["at"], station_b["at"]
    a = client.call("get_truck_station", {**a_at, "load": True})
    b = client.call("get_truck_station", {**b_at, "load": False})
    assert a["load"] and not b["load"] and not b["cargo"], (a, b)

    recipes = client.call("list_recipes", {"item": "Biomass Burner"})["items"]
    bio = next(row for row in recipes if row["recipe"] == "Recipe_GeneratorBiomass_Automated_C")
    ensure_items(client, [{"item": "Cable", "count": 80}, {"item": "Concrete", "count": 100}])
    for site, dx in ((station_a, 13), (station_b, 118)):
        ensure_items(client, bio["ingredients"])
        burner = build_with_recipe_cost(client, "Desc_GeneratorBiomass_Automated_C", ox + dx, oy + 5, oz + 0.6)
        filled = client.call("give_item", {
            "item": "Solid Biofuel", "count": 100, **{f"storage_{axis}": value for axis, value in burner["at"].items()},
        })
        assert filled["target"] == burner["built"] and filled["added"] == 100, filled
        end, supply = (machine_status_at(client, actor["at"], actor["built"])["powerSockets"][0]
                       for actor in (site, burner))
        wire = client.call("wire", {
            **{f"{axis}1": supply[f"p{axis}"] for axis in ("x", "y", "z")},
            **{f"{axis}2": end[f"p{axis}"] for axis in ("x", "y", "z")}, "r1": 1, "r2": 1,
        })
        assert wire["sameCircuit"] and wire["b"]["class"] == site["built"], wire

    def point(x: int, y: int) -> dict[str, float]:
        return {"x": ox + x, "y": oy + y, "z": oz + 0.51}

    forward = [a["pathNode"], point(46, 35), point(76, 39), b["pathNode"]]
    backward = [b["pathNode"], point(107, 13), point(65, 9), point(24, 9), a["pathNode"]]
    for way in (forward, backward):
        for source, destination in zip(way, way[1:]):
            result = client.call("build_vehicle_path", {
                **{f"from_{axis}": value for axis, value in source.items()},
                **{f"to_{axis}": value for axis, value in destination.items()},
            })
            assert "built" in result, result

    drive_at = point(46, 35)
    tractor = build_with_recipe_cost(client, "Tractor", **drive_at, yaw=0)
    for actor, target, slot, item, count in (
        (tractor, "truck", "fuel", "Coal", 20),
        (station_a, "station", "cargo", "Iron Plate", 40),
    ):
        ensure_items(client, [{"item": item, "count": count}])
        result = client.call("stock_truck_transport", {
            **actor["at"], "target": target, "slot": slot, "item": item, "count": count,
        })
        assert result["moved"] == count, result

    route = client.call("set_truck_route", {
        **tractor["at"], "waypoints": [a["waypoint"], b["waypoint"]], "enabled": True,
    })
    assert route["enabled"], route
    deadline = time.monotonic() + 180
    while True:
        status = client.call("set_truck_route", {"id": route["id"]})
        unloaded = client.call("get_truck_station", b_at)
        count = inventory_item_count(unloaded["cargo"], "Iron Plate")
        if count == 40:
            break
        assert time.monotonic() < deadline, (status, unloaded)
        time.sleep(2)
    assert status["enabled"], status
    capture = client.save_capture("wheeled_vehicles_e2e", {
        "mode": "perspective", "x": ox + 56, "y": oy - 55, "z": oz + 44, "yaw": 90, "pitch": -22,
    })
    return f"Autopilot transferred all {count} Iron Plate between the two Truck Stations", capture


def scenario_trains_e2e(client: McpClient, ctx: dict[str, Any]) -> tuple[str, str]:
    client.call("unlock_schematic", {"tier": 7})
    pos = ctx["player_pos"]
    ox, oy, _ = find_clear_flat_origin(client, pos["x"] + 340, pos["y"] + 350)
    samples = [ground_z(client, ox + x, oy + y) for x in (0, 50, 100, 150) for y in (0, 42, 84)]
    oz = max(samples) + 2.5
    client.call("teleport_player", {"x": ox - 10, "y": oy - 10, "z": oz + 7})
    time.sleep(2)
    # The two stations are parallel. The return track connects their opposite ends.
    for y in (oy, oy + 88):
        build_platform(client, ox, y, oz, 12, 4)

    def place(name: str, x: float, y: float, **kwargs: Any) -> dict[str, Any]:
        return build_with_recipe_cost(client, name, x, y, oz + 0.6, **kwargs)

    def connect_end(parent: dict[str, Any], name: str) -> tuple[dict[str, Any], dict[str, Any]]:
        status = client.call("get_rail_platform", parent["at"])
        tail = next(end for end in status["ends"] if end["typeIndex"] == 0 and not end["platformConnected"])
        platform = build_with_recipe_cost(client, name, tail["x"], tail["y"], tail["z"])
        attached = client.call("get_rail_platform", platform["at"])
        assert any(end["platformConnected"] for end in attached["ends"]), attached
        assert attached["trackGraph"] == status["trackGraph"], (status, attached)
        return platform, attached

    source = place("Train Station", ox + 39, oy + 12)
    destination = place("Train Station", ox + 39, oy + 100, yaw=180, flat_z=oz + 0.51)
    groups = []
    for index, station in enumerate((source, destination)):
        solid, _ = connect_end(station, "Freight Platform")
        liquid, liquid_state = connect_end(solid, "Fluid Freight Platform")
        origin = client.call("get_rail_platform", station["at"])
        front = next(end["rail"] for end in origin["ends"] if not end["platformConnected"])
        rear = next(end["rail"] for end in liquid_state["ends"] if not end["platformConnected"])
        for cargo in (solid, liquid):
            mode = client.call("get_rail_platform", {**cargo["at"], "load": index == 0})
            assert mode["load"] == (index == 0) and not mode["cargo"], mode
        direction = ((front["x"] - rear["x"]), (front["y"] - rear["y"]))
        length = math.hypot(*direction)
        groups.append((solid, liquid, front, rear, (direction[0] / length, direction[1] / length)))

    def outside(port: dict[str, Any], vector: tuple[float, float], stand_off: int) -> dict[str, float]:
        return {"x": port["x"] + vector[0] * stand_off, "y": port["y"] + vector[1] * stand_off, "z": port["z"]}

    ensure_items(client, [{"item": "Steel Beam", "count": 200}, {"item": "Steel Pipe", "count": 200}])
    for start, finish in ((groups[0], groups[1]), (groups[1], groups[0])):
        front, rear = start[2], finish[3]
        x2, y2 = finish[4]
        points = [front, outside(front, start[4], 37), outside(rear, (-x2, -y2), 37), rear]
        for a, b in zip(points, points[1:]):
            section = client.call("build_railway", {
                **{f"from_{axis}": a[axis] for axis in ("x", "y", "z")},
                **{f"to_{axis}": b[axis] for axis in ("x", "y", "z")},
            })
            assert "built" in section, section

    rail_a = client.call("get_rail_platform", source["at"])
    rail_b = client.call("get_rail_platform", destination["at"])
    assert rail_a["trackGraph"] >= 0 and rail_a["trackGraph"] == rail_b["trackGraph"], (rail_a, rail_b)

    bio = next(row for row in client.call("list_recipes", {"item": "Biomass Burner"})["items"]
               if row["recipe"] == "Recipe_GeneratorBiomass_Automated_C")
    ensure_items(client, [{"item": "Cable", "count": 100}, {"item": "Copper Sheet", "count": 100}])
    pole = place("Power Pole Mk.3", ox + 69, oy + 8)
    supply = {**pole["at"], "z": pole["at"]["z"] + 10}
    powered = [source, destination]
    for dx in (56, 67, 78, 88):
        ensure_items(client, bio["ingredients"])
        generator = place("Desc_GeneratorBiomass_Automated_C", ox + dx, oy + 2)
        fuel = client.call("give_item", {"item": "Solid Biofuel", "count": 150, **{
            f"storage_{axis}": value for axis, value in generator["at"].items()
        }})
        assert fuel["target"] == generator["built"] and fuel["added"] == 150, fuel
        powered.append(generator)
    packager = place("Packager", ox + 12, oy + 23)
    powered.append(packager)
    for actor in powered:
        status = machine_status_at(client, actor["at"], actor["built"])
        socket = status["powerSockets"][0]
        wire = client.call("wire", {
            **{f"{axis}1": value for axis, value in supply.items()},
            **{f"{axis}2": socket[f"p{axis}"] for axis in ("x", "y", "z")}, "r1": 4, "r2": 1,
        })
        assert wire.get("sameCircuit") or wire.get("alreadyConnected"), wire

    source_solid, source_fluid, rail_start, _, direction = groups[0]
    dest_solid, dest_fluid, _, _, _ = groups[1]
    ensure_items(client, [{"item": "Steel Beam", "count": 80}, {"item": "Packaged Water", "count": 30}])
    filled = client.call("get_rail_platform", {**source_solid["at"], "item": "Steel Beam", "count": 80})
    assert filled["moved"] == 80, filled
    assigned = client.call("set_recipe", {**packager["at"], "recipe": "Recipe_UnpackageWater_C"})
    assert assigned["recipe"] == "Recipe_UnpackageWater_C", assigned
    moved = client.call("transfer_machine_item", {**packager["at"], "slot": "input", "item": "Packaged Water", "count": 30})
    assert moved["moved"] == 30, moved

    def pipe_port(actor: dict[str, Any], direction: str) -> dict[str, Any]:
        args = {f"near_{key}": value for key, value in actor["at"].items()}
        rows = client.call("get_pipe_status", {**args, "radius_m": 2})["buildables"]
        return next(port for row in rows if row["class"] == actor["built"]
                    for port in row["ports"] if port["type"] == direction)

    pipe_between(client, pipe_port(packager, "out"), pipe_port(source_fluid, "in"))
    for name, distance in (("Electric Locomotive", 24), ("Freight Car", 9), ("Freight Car", -6)):
        target = outside(rail_start, direction, distance)
        built = build_with_recipe_cost(client, name, **target)
        assert "built" in built, built
    road = client.call("list_trains")["trains"]
    train = next(row for row in road if len(row["vehicles"]) == 3)
    timetable = client.call("set_train_timetable", {"train_name": train["name"], "stops": [
        {**{f"near_{key}": value for key, value in station["at"].items()}, "rule": "once", "duration": 15}
        for station in (source, destination)
    ], "self_driving": True})
    assert timetable["isSelfDriving"], timetable
    deadline = time.monotonic() + 360
    while True:
        solid = client.call("get_rail_platform", dest_solid["at"])
        fluid = client.call("get_rail_platform", dest_fluid["at"])
        beams = inventory_item_count(solid["cargo"], "Steel Beam")
        water = inventory_item_count(fluid["cargo"], "Water")
        if beams == 80 and water > 0:
            break
        assert time.monotonic() < deadline, (solid, fluid, client.call("list_trains"))
        time.sleep(3)
    evidence = client.save_capture("trains_e2e", {
        "mode": "perspective", "x": ox + 58, "y": oy - 52, "z": oz + 54, "yaw": 90, "pitch": -24,
    })
    return f"Self-driving freight train delivered {beams} Steel Beam and {water / 1000:g} m³ Water", evidence


SCENARIOS = {
    "scenario_awesome_sink_and_shop": scenario_awesome_sink_and_shop,
    "scenario_dimensional_depot": scenario_dimensional_depot,
    "scenario_drones_e2e": scenario_drones_e2e,
    "scenario_nuclear_power": scenario_nuclear_power,
    "scenario_tier9_quantum_and_portals": scenario_tier9_quantum_and_portals,
    "scenario_wheeled_vehicles_e2e": scenario_wheeled_vehicles_e2e,
    "scenario_trains_e2e": scenario_trains_e2e,
    "scenario_session_new_game": scenario_session_new_game,
    "scenario_world_sensing": scenario_world_sensing,
    "scenario_foundations_and_dismantle": scenario_foundations_and_dismantle,
    "scenario_hub_milestone_real": scenario_hub_milestone_real,
    "scenario_basic_power_and_automation": scenario_basic_power_and_automation,
    "scenario_mam_research_real": scenario_mam_research_real,
    "scenario_drop_pods_and_hard_drives": scenario_drop_pods_and_hard_drives,
    "scenario_all_mam_trees": scenario_all_mam_trees,
    "scenario_space_elevator_phase1_real": scenario_space_elevator_phase1_real,
    "scenario_machine_inventory_and_recipe": scenario_machine_inventory_and_recipe,
    "scenario_overclock_and_somersloop": scenario_overclock_and_somersloop,
    "scenario_pipes_and_water_coal_power": scenario_pipes_and_water_coal_power,
    "scenario_oil_refinery_packager_fuel_power": scenario_oil_refinery_packager_fuel_power,
    "scenario_resource_well_and_blender": scenario_resource_well_and_blender,
    "scenario_all_hub_tiers_0_to_9": scenario_all_hub_tiers_0_to_9,
    "scenario_space_elevator_phases_1_to_5_and_victory": scenario_space_elevator_phases_1_to_5_and_victory,
}


# ---------------------------------------------------------------------------
# Game data dump
# ---------------------------------------------------------------------------


def dump_game_data(client: McpClient) -> None:
    prog = client.call("get_progression")
    hub_all = client.call("list_schematics", {"type": "milestone", "include_unlocks": True, "limit": 500})
    tut_all = client.call("list_schematics", {"type": "tutorial", "include_unlocks": True, "limit": 100})
    mam_all = client.call("get_mam_status", {"include_nodes": True})
    alt_all = client.call("list_schematics", {"type": "alternate", "include_unlocks": True, "limit": 500})
    shop_all = client.call("list_schematics", {"type": "resource_sink", "limit": 500})
    recipes_count = client.call("list_recipes", {"limit": 1})

    by_tier: dict[str, list[dict[str, Any]]] = {}
    for s in hub_all.get("schematics", []) + tut_all.get("schematics", []):
        tk = str(s.get("tier", -1))
        by_tier.setdefault(tk, []).append(
            {
                "class": s["class"],
                "name": s["name"],
                "type": s["type"],
                "cost": s["cost"],
                "unlockCount": len(s.get("unlocks", [])),
            }
        )

    out = {
        "capturedAt": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "phase": prog.get("phase", {}),
        "hubTiers": {k: by_tier[k] for k in sorted(by_tier.keys(), key=lambda x: int(x))},
        "mamTrees": mam_all.get("trees", []),
        "counts": {
            "milestones": hub_all.get("totalMatched", 0),
            "tutorials": tut_all.get("totalMatched", 0),
            "alternates": alt_all.get("totalMatched", 0),
            "resourceSink": shop_all.get("totalMatched", 0),
            "mamTrees": mam_all.get("treeCount", 0),
            "totalRecipes": recipes_count.get("totalRecipes", 0),
        },
    }
    GAME_DATA_PATH.write_text(json.dumps(out, indent=2) + "\n", encoding="utf-8")
    print(f"Wrote {GAME_DATA_PATH} ({json.dumps(out['counts'])})")


# ---------------------------------------------------------------------------
# Main runner
# ---------------------------------------------------------------------------


def print_table(rows: list[tuple[str, str, float, str]]) -> None:
    print("\n" + "=" * 100)
    print(f"{'NODE':<38} {'STATUS':<10} {'SEC':>6}  SUMMARY")
    print("-" * 100)
    for nid, status, secs, msg in rows:
        print(f"{nid:<38} {status:<10} {secs:>6.1f}  {msg}")
    print("=" * 100)


def main() -> int:
    if not __debug__:
        print("The harness requires Python assertions. Run without -O or PYTHONOPTIMIZE.", file=sys.stderr)
        return 2
    ap = argparse.ArgumentParser(description="Satisfactory MCP playthrough harness")
    ap.add_argument("--url", default=DEFAULT_MCP_URL)
    ap.add_argument("--wave", type=int, help="Run every capability in a wave and its prerequisites")
    ap.add_argument("--node", action="append", default=[], help="Run specific capabilities and their prerequisites")
    ap.add_argument("--all", action="store_true", help="Run every capability and fail if any cannot run")
    ap.add_argument("--fresh", action="store_true", help="Ensure/reload MCP Harness fresh baseline save")
    ap.add_argument("--dump-game-data", action="store_true", help="Dump live game data to harness/game_data.json")
    ap.add_argument("--no-write", action="store_true", help="Do not update harness/capabilities.yaml")
    args = ap.parse_args()

    client = McpClient(args.url)
    tools = client.list_tools()
    print(f"Connected to {args.url} ({len(tools)} tools)")

    if args.dump_game_data:
        dump_game_data(client)
        if not args.wave and not args.node and not args.all:
            return 0

    nodes = parse_capabilities(CAPABILITIES_PATH)
    by_id = {n["id"]: n for n in nodes}

    wanted: set[str] = set()
    if args.node:
        for nid in args.node:
            if nid not in by_id:
                print(f"Unknown node id: {nid}", file=sys.stderr)
                return 2
            wanted.add(nid)
    elif args.wave is not None:
        for n in nodes:
            if n.get("wave") == args.wave:
                wanted.add(n["id"])
    elif args.all:
        wanted.update(by_id)
    else:
        print("Specify --wave, --node, --all, or --dump-game-data", file=sys.stderr)
        return 2
    if not wanted:
        print("No capabilities match the requested selection", file=sys.stderr)
        return 2

    ordered = topo_sort(nodes, wanted)
    ctx: dict[str, Any] = {}
    new_game_test = any(n["id"] == "session_new_game" for n in ordered)
    sess = get_or_create_harness_session(client, force_fresh=args.fresh or new_game_test)
    ctx["session_action"] = sess["action"]
    print(f"Session ready: {sess['action']} ({sess['save']})")

    results: list[tuple[str, str, float, str]] = []
    passed: set[str] = set()
    wrote_results = False

    for n in ordered:
        nid = n["id"]
        fn = SCENARIOS.get(n.get("scenario", ""))
        if not fn:
            results.append((nid, "MISSING", 0.0, "scenario not implemented"))
            continue
        blocked = [dep for dep in n["prerequisites"] if dep not in passed]
        if blocked:
            results.append((nid, "BLOCKED", 0.0, f"Prerequisites did not pass: {', '.join(blocked)}"))
            continue
        print(f"Running {nid}", flush=True)
        t0 = time.monotonic()
        try:
            info = client.call("get_game_info")
            if not in_harness_world(info) or info.get("worldId") != sess["info"]["worldId"]:
                raise McpError(f"Active world changed since harness setup: {info}")
            summary, ev = fn(client, ctx)
            elapsed = time.monotonic() - t0
            results.append((nid, "PASS", elapsed, summary))
            update = ("passing", f"{ev} | {summary}")
            passed.add(nid)
        except Exception as exc:
            elapsed = time.monotonic() - t0
            msg = str(exc).replace("\n", " ")
            print(f"{nid} failed: {msg}", file=sys.stderr)
            msg = msg[:180]
            results.append((nid, "FAIL", elapsed, msg))
            update = ("failing", msg)
        if not args.no_write:
            update_capabilities_file(CAPABILITIES_PATH, {nid: update})
            wrote_results = True

    print_table(results)
    if wrote_results:
        print(f"Updated {CAPABILITIES_PATH}")

    return 0 if len(passed) == len(ordered) else 1


if __name__ == "__main__":
    raise SystemExit(main())
