#!/usr/bin/env python3
"""Live check of the logistics tools in MCP Loop Test (uses test-only cheats for fixtures)."""

import argparse
import json
import time

from legit_play import Scenario, check
from runner import DEFAULT_MCP_URL, McpClient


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
        print(f"  {tool} -> {json.dumps(reply)[:600]}")
        return reply

    player = call("get_player_state")
    loc = player["positionMeters"]
    px, py = loc["x"] + 15.0, loc["y"] + 15.0
    ground = call("get_ground_z", {"x": px, "y": py})["groundZ_m"]

    def at(dx, dy, dz=0.0):
        return {"x": px + dx, "y": py + dy, "z": ground + dz}

    def spawn(query, point, yaw=0):
        reply = call("spawn_buildable", {"query": query, **point, "yaw": yaw})
        check("error" not in reply, reply)
        return point

    def step(name, func):
        if args.only and name not in args.only.split(","):
            return
        print(f"== {name}")
        try:
            func()
            results[name] = "pass"
        except Exception as error:  # report every step
            results[name] = f"FAIL: {error}"[:400]
            print(f"  FAIL {error}")

    def ground_z():
        grid = call("get_ground_z", {"grid": {"x0": px, "y0": py, "x1": px + 16, "y1": py + 16, "step_m": 4}})
        check(grid["count"] == 25 and len(grid["points"]) == 25, grid)
        listed = call("get_ground_z", {"points": [{"x": px, "y": py}, {"x": px + 5, "y": py}]})
        check(listed["count"] == 2 and listed["points"][0][2] is not None, listed)
        too_many = call("get_ground_z", {"grid": {"x0": 0, "y0": 0, "x1": 100, "y1": 100, "step_m": 1}}, allow_error=True)
        check("error" in too_many, too_many)

    state = {}

    def belts():
        call("unlock_schematic", {"tier": 2})
        call("give_item", {"item": "Iron Plate", "count": 200})
        a = spawn("Build_StorageContainerMk1_C", at(0, 0))
        b = spawn("Build_StorageContainerMk1_C", at(20, 0))
        state.update(a=a, b=b)
        preview = call("build_belt", {"from_x": a["x"], "from_y": a["y"], "from_z": a["z"] + 1,
                                      "to_x": b["x"], "to_y": b["y"], "to_z": b["z"] + 1, "dry_run": True})
        check(preview.get("dryRun") and preview["from"]["actor"] and preview["to"]["port"], preview)
        before = call("get_player_inventory")
        loose = call("build_belt", {"from_x": a["x"], "from_y": a["y"], "from_z": a["z"] + 1,
                                    "to_x": a["x"], "to_y": a["y"] - 25, "to_z": a["z"], "radius_m": 3}, allow_error=True)
        check("does not snap" in loose.get("error", ""), loose)
        check(call("get_player_inventory") == before, "strict refusal changed inventory")
        built = call("build_belt", {"from_x": a["x"], "from_y": a["y"], "from_z": a["z"] + 1,
                                    "to_x": b["x"], "to_y": b["y"], "to_z": b["z"] + 1})
        check(built.get("built") and built["snapped"] == {"from": True, "to": True}, built)
        state["belt_from"], state["belt_to"] = built["from"], built["to"]

    def belt_status():
        frm, to = state["belt_from"]["at"], state["belt_to"]["at"]
        mid = {k: (frm[k] + to[k]) / 2 for k in "xyz"}
        empty = call("get_belt_status", {**mid, "radius_m": 6})["belts"][0]
        check(empty["source"]["actor"] == state["belt_from"]["actor"], empty)
        check(empty["destination"]["actor"] == state["belt_to"]["actor"], empty)
        check(empty["length_m"] > 5 and empty["tier"] == 1 and empty["state"] in ("empty", "moving"), empty)
        call("transfer_machine_item", {**state["a"], "radius_m": 3, "slot": "storage", "item": "Iron Plate", "count": 50})
        moving = scenario.until(lambda: call("get_belt_status", {**mid, "radius_m": 6})["belts"][0],
                                lambda row: row.get("items", 0) > 0, timeout=30, interval=2)
        check(moving["state"] == "moving" and moving["itemCounts"][0]["item"] == "Iron Plate", moving)

    def route():
        c = spawn("Build_StorageContainerMk1_C", at(0, 30))
        d = spawn("Build_StorageContainerMk1_C", at(30, 45))
        points = [{**c, "z": c["z"] + 1}, at(10, 36), at(22, 36), {**d, "z": d["z"] + 1}]
        preview = call("build_belt_route", {"points": points, "dry_run": True})
        check(preview["valid"] and len(preview["previews"]) == 3 and preview["totalCost"], preview)
        built = call("build_belt_route", {"points": points})
        check(built["placedSpans"] == 3, built)
        last = built["results"][-1]
        check(last["snapped"]["to"] is True, last)

    def recipes():
        m = spawn("Build_ConstructorMk1_C", at(-20, 0))
        state["m"] = m
        reply = call("set_recipe", {**m, "radius_m": 5, "product": "Iron Plate"})
        check(reply["recipeSet"] and reply["activeRecipe"] == reply["recipe"], reply)
        clock = call("configure_machine", {**m, "radius_m": 5, "clock_percent": 50})
        check(clock["applied"] and abs(clock["pendingClockPercent"] - 50) < 0.01, clock)

    def shards():
        m = state["m"]
        call("give_item", {"item": "Somersloop", "count": 1})
        call("give_item", {"item": "Power Shard", "count": 1})
        first = call("transfer_machine_item", {**m, "radius_m": 5, "slot": "potential", "item": "Somersloop"}, allow_error=True)
        print("  before research:", first)
        call("unlock_mam_tree", {"tree": "all", "unlock_all_nodes": True})
        sloop = call("transfer_machine_item", {**m, "radius_m": 5, "slot": "potential", "item": "Somersloop"})
        check(sloop["moved"] == 1 and sloop["maxProductionMultiplier"] > 1, sloop)
        shard = call("transfer_machine_item", {**m, "radius_m": 5, "slot": "potential", "item": "Power Shard"})
        check(shard["moved"] == 1 and shard["maxClockPercent"] > 100, shard)
        boost = call("configure_machine", {**m, "radius_m": 5, "production_multiplier": sloop["maxProductionMultiplier"]})
        check(boost["applied"], boost)

    def splitter():
        s = spawn("Build_ConveyorAttachmentSplitterSmart_C", at(-20, 20, 1))
        reply = call("configure_smart_splitter", {**s, "outputs": ["Iron Plate", "overflow", []]})
        check(reply["applied"] and [o["items"] for o in reply["outputs"]] == [["Iron Plate"], ["overflow"], ["none"]], reply)
        refused = call("configure_smart_splitter", {**s, "outputs": [["Iron Plate", "Iron Rod"], "any", "none"]}, allow_error=True)
        check("Programmable" in refused.get("error", ""), refused)

    def drones():
        p = spawn("Build_DroneStation_C", at(-40, 40))
        q = spawn("Build_DroneStation_C", at(-40, 80))
        reply = call("configure_drone_port", {**p, "pair_x": q["x"], "pair_y": q["y"], "pair_z": q["z"]})
        check(reply["applied"] and reply["pairedWith"], reply)

    def shop():
        s = spawn("Build_ResourceSinkShop_C", at(40, -20))
        box = spawn("Build_StorageContainerMk1_C", at(40, -35))
        bundles = call("list_schematics", {"type": "resource_sink", "query": "Bundle", "limit": 5})
        print("  bundles:", json.dumps(bundles)[:400])
        names = [row.get("name") or row.get("class") for row in bundles.get("schematics", [])]
        check(names, bundles)
        call("give_item", {"item": "FICSIT Coupon", "count": 50})
        bought = call("buy_sink_schematic", {**s, "schematic": names[0]})
        check(bought.get("purchased") and bought.get("shopInventory"), bought)
        item = bought["shopInventory"][0]["item"]
        moved = call("transfer_items", {"from": {**s, "slot": "shop", "radius_m": 5},
                                        "to": {**box, "slot": "storage", "radius_m": 3}, "item": item, "count": 1})
        check(moved["moved"] == 1, moved)

    for name, func in (("ground_z", ground_z), ("belts", belts), ("belt_status", belt_status), ("route", route),
                       ("recipes", recipes), ("shards", shards), ("splitter", splitter), ("drones", drones), ("shop", shop)):
        step(name, func)
    print(json.dumps(results, indent=1))


if __name__ == "__main__":
    main()
