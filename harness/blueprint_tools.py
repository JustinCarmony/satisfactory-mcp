#!/usr/bin/env python3
"""Live verification of blueprint tools in MCP Loop Test (uses test-only cheats for fixture setup)."""

import argparse
import json

from legit_play import Scenario, check
from runner import DEFAULT_MCP_URL, McpClient


def inv_map(items):
    out = {}
    for row in items or []:
        out[row["item"]] = out.get(row["item"], 0) + int(row["count"])
    return out


def cost_map(cost_rows, key="required"):
    out = {}
    for row in cost_rows or []:
        out[row["item"]] = out.get(row["item"], 0) + int(row[key])
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", default=DEFAULT_MCP_URL)
    parser.add_argument("--only", default="", help="comma list of steps")
    args = parser.parse_args()
    scenario = Scenario(McpClient(args.url))
    scenario.bind()
    results = {}

    def call(tool, params=None, **kwargs):
        reply = scenario.call(tool, params or {}, **kwargs)
        print(f"  {tool} -> {json.dumps(reply)[:1500]}")
        return reply

    def storage_inv(point):
        res = call("list_storages", {
            "near_x": point["x"], "near_y": point["y"], "near_z": point["z"],
            "radius_m": 4, "include_empty": True, "limit": 5,
        })
        check(res.get("storages"), res)
        return inv_map(res["storages"][0].get("items", []))

    def stock_storage(point, items):
        for name, count in items.items():
            r = call("give_item", {
                "item": name, "count": count,
                "storage_x": point["x"], "storage_y": point["y"], "storage_z": point["z"],
            })
            check(r.get("added", 0) >= count, f"failed to stock {count} {name}: {r}")

    def total_buildables():
        return call("get_buildables_summary")["totalBuildables"]

    def step(name, func):
        if args.only and name not in args.only.split(","):
            return
        print(f"== {name}")
        try:
            func()
            results[name] = "pass"
        except Exception as error:
            results[name] = f"FAIL: {error}"[:400]
            print(f"  FAIL {error}")

    # Pick a clean flat deck built high enough above terrain near the player so all layouts have clean floor.
    player = call("get_player_state")
    loc = player["positionMeters"]
    base_x = round(loc["x"] / 8.0) * 8.0 + 40.0
    base_y = round(loc["y"] / 8.0) * 8.0 + 40.0
    gz = call("get_ground_z", {"x": base_x, "y": base_y})["groundZ_m"]
    check(gz is not None, "no ground at test site")
    deck_z = round(gz + 8.0, 1)  # 1m foundation center; top surface is deck_z + 0.5
    top_z = round(deck_z + 0.5, 2)

    state = {}

    def setup_unlocks_and_deck():
        # Unlock MAM (for overclocking) and Tier 2 first; verify FICSIT Blueprints gate if Tier 4 isn't unlocked yet.
        call("unlock_mam_tree", {"tree": "all", "unlock_all_nodes": True})
        call("unlock_schematic", {"tier": 2})
        # Give concrete & plates for the 14x12 deck first so starter inventory slots don't fill up.
        call("give_item", {"item": "Concrete", "count": 900})
        call("give_item", {"item": "Iron Plate", "count": 400})

        # Build a clean flat 14x12 foundation deck (112m x 96m) in batches.
        tiles = []
        for ix in range(14):
            for iy in range(12):
                tiles.append({
                    "query": "Recipe_Foundation_8x1_01_C",
                    "x": base_x + ix * 8.0,
                    "y": base_y + iy * 8.0,
                    "z": deck_z,
                    "flat_z": deck_z,
                })
        for start in range(0, len(tiles), 25):
            r = call("build_many", {"items": tiles[start:start + 25]})
            check(r.get("built", 0) == len(tiles[start:start + 25]), r)

        # Now stock remaining materials for fixtures.
        call("give_item", {"item": "Iron Plate", "count": 400})
        call("give_item", {"item": "Iron Rod", "count": 400})
        call("give_item", {"item": "Wire", "count": 500})
        call("give_item", {"item": "Cable", "count": 400})
        call("give_item", {"item": "Concrete", "count": 400})
        call("give_item", {"item": "Portable Miner", "count": 2})

        # Build two storage containers squarely inside the deck (tiles 1,1 and 2,1).
        rich = {"x": base_x + 8.0, "y": base_y + 8.0, "z": top_z}
        poor = {"x": base_x + 16.0, "y": base_y + 8.0, "z": top_z}
        r_rich = call("build", {"query": "Storage Container", **rich, "yaw": 0})
        check("built" in r_rich, r_rich)
        rich = r_rich["at"]
        r_poor = call("build", {"query": "Storage Container", **poor, "yaw": 0})
        check("built" in r_poor, r_poor)
        poor = r_poor["at"]
        stock_storage(rich, {
            "Iron Rod": 400, "Iron Plate": 400, "Wire": 600, "Cable": 300, "Concrete": 400,
        })
        stock_storage(poor, {"Iron Plate": 1})
        state["rich"] = rich
        state["poor"] = poor

    def miner_smelter_capture():
        # Find an Iron/Copper/Limestone node near player to build a real Miner + Belt + Smelter.
        nodes = call("get_resource_nodes", {"near_x": loc["x"], "near_y": loc["y"], "radius_m": 400, "limit": 30})
        node = None
        for n in nodes.get("nodes", []):
            if not n.get("isDeposit") and n.get("resource") in ("Iron Ore", "Copper Ore", "Limestone"):
                # Check if unoccupied by dry-running a Miner Mk.1
                dry = call("build", {"query": "Miner Mk.1", "x": n["x"], "y": n["y"], "z": n["z"], "dry_run": True})
                if dry.get("valid"):
                    node = n
                    break
        check(node is not None, f"no free resource node found: {nodes}")

        m = call("build", {"query": "Miner Mk.1", "x": node["x"], "y": node["y"], "z": node["z"], "yaw": 0})
        check("built" in m, m)
        m_at = m["at"]
        # Read miner output port to place smelter directly in front of it.
        m_stat = call("get_machine_status", {"near_x": m_at["x"], "near_y": m_at["y"], "near_z": m_at["z"], "radius_m": 5})
        check(m_stat.get("machines"), m_stat)
        out_port = next(c for c in m_stat["machines"][0]["connections"] if c["dir"] == "out")
        # Find a gentle-slope spot ~18-26m in front of the miner output so the belt stays below max incline.
        # Smelter yaw 0 has Input0 at dy=-3 (facing +Y); yaw 90 has Input0 at dx=+3 (facing -X), etc.
        dx = out_port["cx"] - m_at["x"]
        dy = out_port["cy"] - m_at["y"]
        ux, uy = (1.0 if dx >= 0 else -1.0, 0.0) if abs(dx) >= abs(dy) else (0.0, 1.0 if dy >= 0 else -1.0)
        syaw = 0 if uy > 0 else (180 if uy < 0 else (-90 if ux > 0 else 90))
        candidates = [
            (out_port["cx"] + ux * 16.0, out_port["cy"] + uy * 16.0),
            (out_port["cx"] + ux * 22.0, out_port["cy"] + uy * 22.0),
            (out_port["cx"] + ux * 14.0 - uy * 12.0, out_port["cy"] + uy * 14.0 + ux * 12.0),
            (out_port["cx"] + ux * 14.0 + uy * 12.0, out_port["cy"] + uy * 14.0 - ux * 12.0),
        ]
        sm = None
        for sx, sy in candidates:
            sgz = call("get_ground_z", {"x": sx, "y": sy})["groundZ_m"]
            if sgz is None:
                continue
            horiz = ((sx - out_port["cx"]) ** 2 + (sy - out_port["cy"]) ** 2) ** 0.5
            if abs(sgz - m_at["z"]) > horiz * 0.25:
                continue
            cand = call("build", {"query": "Smelter", "x": sx, "y": sy, "z": sgz, "yaw": syaw})
            if "built" in cand:
                sm = cand
                break
        check(sm is not None and "built" in sm, f"could not place smelter on level ground near {m_at}")
        sm_at = sm["at"]
        rec = call("set_recipe", {**sm_at, "radius_m": 4, "product": "Iron Ingot"})
        check(rec.get("recipeSet"), rec)
        cfg = call("configure_machine", {**sm_at, "radius_m": 4, "clock_percent": 75})
        check(cfg.get("applied"), cfg)
        belt = call("build_belt", {
            "from_x": out_port["cx"], "from_y": out_port["cy"], "from_z": out_port["cz"],
            "to_x": sm_at["x"], "to_y": sm_at["y"], "to_z": sm_at["z"] + 1.0,
            "radius_m": 6.0, "query": "Conveyor Belt Mk.1",
        })
        check(belt.get("built") and belt.get("snapped") == {"from": True, "to": True}, belt)

        # Capture Miner + Belt + Smelter (radius 40m covers both machines).
        cap = call("blueprint_capture", {
            "name": "test_miner_smelter",
            "anchor": m_at,
            "radius_m": 40,
        })
        check(cap.get("saved") and cap.get("pieceCount") >= 2 and cap.get("beltCount") == 1, cap)
        listed = call("blueprint_list")
        check(any(b["name"] == "test_miner_smelter" for b in listed.get("blueprints", [])), listed)
        got = call("blueprint_get", {"name": "test_miner_smelter"})
        check(got.get("name") == "test_miner_smelter" and len(got["blueprint"]["belts"]) == 1, got)

        # Verify FICSIT Blueprints gate before Tier 4 unlock (if not already unlocked in this save).
        prev_bare = call("blueprint_preview", {
            "name": "test_miner_smelter",
            "x": base_x + 40.0, "y": base_y + 40.0, "z": top_z,
        })
        check(prev_bare.get("pass") is False, f"miner on bare deck should fail preview: {prev_bare}")
        if not prev_bare.get("blueprintsUnlocked"):
            check(any("FICSIT Blueprints" in u for u in prev_bare.get("missingUnlocks", [])), prev_bare)
        # Ensure failing preview causes blueprint_place to refuse without changing world or inventory.
        before_b = total_buildables()
        before_inv = inv_map(call("get_player_inventory")["items"])
        refused = call("blueprint_place", {
            "name": "test_miner_smelter",
            "x": base_x + 40.0, "y": base_y + 40.0, "z": top_z,
        }, allow_error=True)
        check(refused.get("placed") is False, refused)
        check(total_buildables() == before_b, "failed place changed buildable count")
        check(inv_map(call("get_player_inventory")["items"]) == before_inv, "failed place changed inventory")

        # Now unlock Tier 4 (FICSIT Blueprints) so placement tests proceed legitimately.
        call("unlock_schematic", {"tier": 4})

    def row_capture():
        # Build a 3-Smelter row with 1 Splitter, 3 Belts, 2 Power Poles, and 4 paid Wires on the deck.
        # Layout around origin (rx, ry, top_z):
        #   Splitter at (rx, ry) yaw 0 (input -X, outputs +X, +Y, -Y)
        #   Smelter 0 at (rx + 12, ry - 10) yaw 0, recipe Iron Ingot, clock 50%
        #   Smelter 1 at (rx + 12, ry)      yaw 0, recipe Iron Ingot, clock 75%
        #   Smelter 2 at (rx + 12, ry + 10) yaw 0, recipe Iron Ingot, clock 100%
        #   Pole 0 at (rx + 6, ry - 5), Pole 1 at (rx + 6, ry + 5)
        rx = base_x + 16.0
        ry = base_y + 36.0
        state["row_origin"] = {"x": rx, "y": ry, "z": top_z}

        sp = call("build", {"query": "Recipe_ConveyorAttachmentSplitter_C", "x": rx, "y": ry, "z": top_z, "yaw": 0})
        check("built" in sp, sp)

        sm_positions = [
            (rx + 12.0, ry - 10.0, 50),
            (rx + 12.0, ry, 75),
            (rx + 12.0, ry + 10.0, 100),
        ]
        smelters = []
        for sx, sy, clk in sm_positions:
            r = call("build", {"query": "Smelter", "x": sx, "y": sy, "z": top_z, "yaw": 0})
            check("built" in r, r)
            rec = call("set_recipe", {**r["at"], "radius_m": 3, "product": "Iron Ingot"})
            check(rec.get("recipeSet"), rec)
            if clk != 100:
                cfg = call("configure_machine", {**r["at"], "radius_m": 3, "clock_percent": clk})
                check(cfg.get("applied"), cfg)
            smelters.append(r["at"])

        poles = []
        for px, py in ((rx + 6.0, ry - 5.0), (rx + 6.0, ry + 5.0)):
            p = call("build", {"query": "Power Pole Mk.1", "x": px, "y": py, "z": top_z, "yaw": 0})
            check("built" in p, p)
            poles.append(p["at"])

        # Connect splitter outputs to each smelter input (radius_m=4 finds each free splitter output).
        for sm in smelters:
            b = call("build_belt", {
                "from_x": rx, "from_y": ry, "from_z": top_z + 1.0,
                "to_x": sm["x"], "to_y": sm["y"], "to_z": sm["z"] + 1.0,
                "from_radius_m": 4.0, "to_radius_m": 6.0, "query": "Conveyor Belt Mk.1",
            })
            check(b.get("built") and b.get("snapped") == {"from": True, "to": True}, b)

        # Paid wires: Pole0->Pole1, Pole0->Sm0, Pole0->Sm1, Pole1->Sm2.
        wire_pairs = [
            (poles[0], poles[1]),
            (poles[0], smelters[0]),
            (poles[0], smelters[1]),
            (poles[1], smelters[2]),
        ]
        for a, b in wire_pairs:
            w = call("wire", {
                "x1": a["x"], "y1": a["y"], "z1": a["z"] + 4.0,
                "x2": b["x"], "y2": b["y"], "z2": b["z"] + 4.0,
                "r1": 8.0, "r2": 8.0, "charge_from": "player",
            })
            check("built" in w and w.get("sameCircuit"), w)

        # Capture the row (excluding foundations; radius 18m excludes the storage containers at y+8).
        cap = call("blueprint_capture", {
            "name": "test_smelter_row",
            "anchor": {"x": rx, "y": ry, "z": top_z},
            "radius_m": 18,
            "include_foundations": False,
        })
        check(cap.get("saved"), cap)
        check(cap["pieceCount"] == 6, f"expected 6 pieces: {cap}")
        check(cap["beltCount"] == 3, f"expected 3 belts: {cap}")
        check(cap["wireCount"] == 4, f"expected 4 wires: {cap}")

        # Also test capture by explicit ids from find_buildables.
        found = call("find_buildables", {"near_x": rx + 6.0, "near_y": ry, "near_z": top_z, "radius_m": 18, "limit": 50})
        ids = [item["id"] for item in found.get("items", [])
               if any(k in item["class"] for k in ("Smelter", "Splitter", "PowerPole"))]
        check(len(ids) == 6, f"expected 6 ids: {ids}")
        cap_ids = call("blueprint_capture", {"name": "test_smelter_row_ids", "ids": ids, "anchor": {"x": rx, "y": ry, "z": top_z}})
        check(cap_ids.get("saved") and cap_ids["pieceCount"] == 6 and cap_ids["beltCount"] == 3 and cap_ids["wireCount"] == 4, cap_ids)

    def preview_checks():
        rich = state["rich"]
        poor = state["poor"]
        orig = state["row_origin"]
        clean = {"x": base_x + 56.0, "y": base_y + 32.0, "z": top_z}
        state["clean_one"] = clean

        # 1) Clean deck preview at yaw 0 and yaw 90.
        p0 = call("blueprint_preview", {
            "name": "test_smelter_row", **clean, "yaw": 0,
            "charge_from": "storage", "storage_x": rich["x"], "storage_y": rich["y"], "storage_z": rich["z"],
        })
        check(p0.get("pass") is True and p0.get("blueprintsUnlocked") is True, p0)
        check(p0["wallet"]["canAfford"] is True and len(p0["totalCost"]) > 0, p0)
        state["single_cost"] = cost_map(p0["totalCost"], "required")

        # 2) Blocked spot preview (directly on top of original row) -> must fail with overlap, charge nothing.
        before_b = total_buildables()
        before_inv = storage_inv(rich)
        blocked = call("blueprint_preview", {
            "name": "test_smelter_row", **orig, "yaw": 0,
            "charge_from": "storage", "storage_x": rich["x"], "storage_y": rich["y"], "storage_z": rich["z"],
        })
        check(blocked.get("pass") is False, blocked)
        check(any(pc.get("overlap") for pc in blocked["copies"][0]["pieces"]), blocked)
        refused_blocked = call("blueprint_place", {
            "name": "test_smelter_row", **orig, "yaw": 0,
            "charge_from": "storage", "storage_x": rich["x"], "storage_y": rich["y"], "storage_z": rich["z"],
        }, allow_error=True)
        check(refused_blocked.get("placed") is False, refused_blocked)
        check(total_buildables() == before_b, "blocked place changed buildables")
        check(storage_inv(rich) == before_inv, "blocked place charged wallet")

        # 3) Too little money (poor storage with 1 Iron Plate) -> must fail, charge nothing.
        before_poor = storage_inv(poor)
        broke = call("blueprint_preview", {
            "name": "test_smelter_row", **clean, "yaw": 0,
            "charge_from": "storage", "storage_x": poor["x"], "storage_y": poor["y"], "storage_z": poor["z"],
        })
        check(broke.get("pass") is False and broke["wallet"]["canAfford"] is False, broke)
        check(any(c.get("shortfall", 0) > 0 for c in broke.get("totalCost", [])), broke)
        refused_broke = call("blueprint_place", {
            "name": "test_smelter_row", **clean, "yaw": 0,
            "charge_from": "storage", "storage_x": poor["x"], "storage_y": poor["y"], "storage_z": poor["z"],
        }, allow_error=True)
        check(refused_broke.get("placed") is False, refused_broke)
        check(total_buildables() == before_b, "broke place changed buildables")
        check(storage_inv(poor) == before_poor, "broke place changed poor wallet")

    def place_one_and_compare():
        rich = state["rich"]
        target = state["clean_one"]
        prev = call("blueprint_preview", {
            "name": "test_smelter_row", **target, "yaw": 90,
            "charge_from": "storage", "storage_x": rich["x"], "storage_y": rich["y"], "storage_z": rich["z"],
        })
        check(prev.get("pass") is True, prev)
        expected_cost = cost_map(prev["totalCost"], "required")
        before_inv = storage_inv(rich)

        placed = call("blueprint_place", {
            "name": "test_smelter_row", **target, "yaw": 90,
            "charge_from": "storage", "storage_x": rich["x"], "storage_y": rich["y"], "storage_z": rich["z"],
        })
        check(placed.get("placed") is True and placed.get("verified") is True, placed)
        check(placed.get("chargeMatchesPreview") is True, f"charge != preview: {placed}")
        after_inv = storage_inv(rich)
        actual_delta = {k: before_inv.get(k, 0) - after_inv.get(k, 0)
                        for k in set(before_inv) | set(after_inv)
                        if before_inv.get(k, 0) - after_inv.get(k, 0) != 0}
        check(actual_delta == expected_cost, f"wallet delta {actual_delta} != preview {expected_cost}")

        # Verify machines: count, recipes, clocks, power network!
        # At yaw 90, the row extends along +Y (+12m), so center is around (target.x, target.y + 12).
        mach = call("get_machine_status", {
            "near_x": target["x"], "near_y": target["y"] + 12.0, "near_z": target["z"], "radius_m": 16, "limit": 20,
        })
        smelters = [m for m in mach.get("machines", []) if "Smelter" in m["class"]]
        check(len(smelters) == 3, f"expected 3 smelters: {mach}")
        recipes = sorted(m.get("recipe") for m in smelters)
        clocks = sorted(round(m.get("pendingClockPercent", 0)) for m in smelters)
        check(recipes == ["Recipe_IngotIron_C"] * 3, f"recipes mismatch: {recipes}")
        check(clocks == [50, 75, 100], f"clocks mismatch: {clocks}")

        # Verify all 3 belts with get_belt_status.
        pts = []
        for s in smelters:
            in_conn = next(c for c in s["connections"] if c["dir"] == "in")
            pts.append({"x": in_conn["cx"], "y": in_conn["cy"], "z": in_conn["cz"]})
        bs = call("get_belt_status", {"points": pts, "radius_m": 3})
        for row in bs.get("belts", []):
            check(row.get("source") and "Splitter" in row["source"]["class"], row)
            check(row.get("destination") and "Smelter" in row["destination"]["class"], row)

        # Verify power wiring via power_check (all 3 smelters on a circuit).
        pw = call("power_check", {"near_x": target["x"], "near_y": target["y"] + 12.0, "radius_m": 16})
        wired_smelters = [c for c in pw.get("powerConsumers", []) if "Smelter" in c["owner"] and c.get("net")]
        check(len(wired_smelters) == 3, f"expected 3 wired smelters: {pw}")

    def place_repeat_three():
        rich = state["rich"]
        # Place 3 copies along +X with step 32m at yaw 90 (rotated row is ~29m wide in X, 16m in Y).
        origin = {"x": base_x + 20.0, "y": base_y + 68.0, "z": top_z}
        repeat = {"count": 3, "step": {"x": 32.0, "y": 0.0, "z": 0.0}}
        prev = call("blueprint_preview", {
            "name": "test_smelter_row", **origin, "yaw": 90, "repeat": repeat,
            "charge_from": "storage", "storage_x": rich["x"], "storage_y": rich["y"], "storage_z": rich["z"],
        })
        check(prev.get("pass") is True and prev.get("repeatCount") == 3, prev)
        expected_cost = cost_map(prev["totalCost"], "required")
        for item, qty in state["single_cost"].items():
            check(expected_cost.get(item) == qty * 3, f"3x cost mismatch for {item}: {expected_cost} vs 3x {state['single_cost']}")

        before_inv = storage_inv(rich)
        placed = call("blueprint_place", {
            "name": "test_smelter_row", **origin, "yaw": 90, "repeat": repeat,
            "charge_from": "storage", "storage_x": rich["x"], "storage_y": rich["y"], "storage_z": rich["z"],
        })
        check(placed.get("placed") is True and placed.get("copiesPlaced") == 3 and placed.get("verified") is True, placed)
        check(placed.get("chargeMatchesPreview") is True, placed)
        check(placed["totals"] == {"pieces": 18, "belts": 9, "pipes": 0, "wires": 12}, placed["totals"])

        after_inv = storage_inv(rich)
        actual_delta = {k: before_inv.get(k, 0) - after_inv.get(k, 0)
                        for k in set(before_inv) | set(after_inv)
                        if before_inv.get(k, 0) - after_inv.get(k, 0) != 0}
        check(actual_delta == expected_cost, f"3x wallet delta {actual_delta} != preview {expected_cost}")

        # Verify each of the 3 copies has 3 smelters with recipes, clocks, and connected belts.
        for i in range(3):
            cx = origin["x"] + i * 32.0
            cy = origin["y"] + 12.0
            mach = call("get_machine_status", {"near_x": cx, "near_y": cy, "near_z": top_z, "radius_m": 12, "limit": 10})
            smelters = [m for m in mach.get("machines", []) if "Smelter" in m["class"]]
            check(len(smelters) == 3, f"copy {i} smelters: {mach}")
            clocks = sorted(round(m.get("pendingClockPercent", 0)) for m in smelters)
            check(clocks == [50, 75, 100], f"copy {i} clocks: {clocks}")
            pts = []
            for s in smelters:
                in_conn = next(c for c in s["connections"] if c["dir"] == "in")
                pts.append({"x": in_conn["cx"], "y": in_conn["cy"], "z": in_conn["cz"]})
            bs = call("get_belt_status", {"points": pts, "radius_m": 3})
            for row in bs.get("belts", []):
                check(row.get("source") and "Splitter" in row["source"]["class"], row)

    for name, func in (
        ("setup_unlocks_and_deck", setup_unlocks_and_deck),
        ("miner_smelter_capture", miner_smelter_capture),
        ("row_capture", row_capture),
        ("preview_checks", preview_checks),
        ("place_one_and_compare", place_one_and_compare),
        ("place_repeat_three", place_repeat_three),
    ):
        step(name, func)

    print(json.dumps(results, indent=1))
    if any(v != "pass" for v in results.values()):
        raise SystemExit(1)


if __name__ == "__main__":
    main()
