#!/usr/bin/env python3
"""Live paid-play acceptance scenarios. Mutations are confined to MCP Loop Test."""

from __future__ import annotations

import argparse
from collections import Counter
import json
import math
import sys
import time

from runner import DEFAULT_MCP_URL, McpClient, McpError

SESSION = "MCP Loop Test"
KIT = {"Iron Ore": 100, "Copper Ore": 50, "Limestone": 50, "Leaves": 100, "Wood": 25}
ORE = {"Iron Ore", "Copper Ore", "Limestone"}
RECIPE = {
    "Iron Rod": "Recipe_IronRod_C",
    "Iron Plate": "Recipe_IronPlate_C",
    "Iron Ingot": "Recipe_IngotIron_C",
    "Copper Ingot": "Recipe_IngotCopper_C",
    "Wire": "Recipe_Wire_C",
    "Cable": "Recipe_Cable_C",
    "Concrete": "Recipe_Concrete_C",
}


def check(condition, *details):
    if not condition:
        raise McpError(str(details))


def xyz(point):
    return {axis: point[axis] for axis in "xyz"}


def distance(a, b):
    return math.dist(tuple(xyz(a).values()), tuple(xyz(b).values()))


class Scenario:
    def __init__(self, client):
        self.client = client
        self.world = None

    def info(self):
        return self.client.call("get_game_info", allow_error=True, timeout=10)

    def call(self, tool, args=None, **kwargs):
        info = self.info()
        check(info.get("sessionName") == SESSION and info["worldId"] == self.world
              and info["hasPawn"] and not info["inMainMenu"], info)
        return self.client.call(tool, args, **kwargs)

    def until(self, func, okay, timeout=60, interval=0.25):
        deadline = time.monotonic() + timeout
        last = None
        while time.monotonic() < deadline:
            last = func()
            if okay(last):
                return last
            time.sleep(interval)
        raise McpError(f"Live deadline expired. Last result {last}")

    def bind(self):
        info = self.info()
        check(info.get("sessionName") == SESSION and not info["inMainMenu"] and info["hasPawn"], info)
        self.world = info["worldId"]
        return info

    def new_game(self):
        before = self.bind()
        self.call("new_game", {"session_name": SESSION, "skip_onboarding": False})
        self.until(self.info, lambda info: info.get("sessionName") == SESSION and info["hasPawn"]
                   and not info["inMainMenu"] and info["worldId"] != before["worldId"])
        return self.bind()

    def inventory(self):
        items = self.call("get_player_inventory")["items"]
        counts = Counter()
        for row in items:
            counts[row["item"]] += row["count"]
        return counts

    def teleport(self, point, *, height=1.2):
        self.call("teleport_player", {**xyz(point), "z": point["z"] + height})

    def timed(self, tool, point, cycles, recipe=None):
        args = {**xyz(point), "cycles": cycles}
        if recipe:
            args["recipe"] = recipe
        before = self.info()["worldTimeSeconds"]
        started = self.call(tool, args)
        check(started["completedCycles"] == 0, started)
        if started["secondsPerCycle"] * cycles >= 2:
            rejected = self.call(tool, args, allow_error=True)
            check("already active" in rejected.get("error", ""), rejected)
        waiting_since = None

        def poll():
            nonlocal waiting_since
            status = self.call(tool, {"action": "status"})
            if status["state"] == "waiting":
                if waiting_since is None:
                    waiting_since = time.monotonic()
                elif time.monotonic() - waiting_since >= 1.5:
                    self.call(tool, {"action": "cancel"})
                    raise McpError(f"{tool} lost reach: {status}")
            else:
                waiting_since = None
            return status

        try:
            status = self.until(poll, lambda row: row["state"] in {"completed", "stopped"},
                                timeout=cycles * started["secondsPerCycle"] + 25)
        except McpError:
            self.call(tool, {"action": "cancel"}, allow_error=True)
            raise
        elapsed = self.info()["worldTimeSeconds"] - before
        check(elapsed + 0.1 >= status["completedCycles"] * started["secondsPerCycle"], elapsed, status)
        return status

    def mine(self, ore, needed, origin):
        nodes = self.call("get_resource_nodes", {"resource": ore, "limit": 300,
                          "near_x": origin["x"], "near_y": origin["y"], "radius_m": 1100})["nodes"]
        nodes = sorted((row for row in nodes if row["resource"] == ore and not row["isDeposit"]),
                       key=lambda row: (
                           0 if ore == "Iron Ore" and -550 < row["x"] < -485 and 2290 < row["y"] < 2320 else 1,
                           {"Pure": 0, "Normal": 1, "Impure": 2}.get(row["purity"], 3),
                           distance(origin, row),
                       ))
        check(nodes, ore, origin)
        for node in nodes[:10]:
            for offset in ((1.5, 0), (-1.5, 0), (0, 1.5), (0, -1.5), (0, 0)):
                try:
                    point = {**xyz(node), "x": node["x"] + offset[0], "y": node["y"] + offset[1]}
                    if ore == "Limestone":
                        ground = self.call("get_ground_z", {"x": point["x"], "y": point["y"]}).get("groundZ_m")
                        if ground is not None and abs(ground - node["z"]) < 4:
                            point["z"] = ground
                    self.teleport(point, height=1.0 if ore == "Limestone" else 1.2)
                    before = self.inventory()[ore]
                    while before < needed:
                        amount = {"Impure": 1, "Normal": 2, "Pure": 3}[node["purity"]]
                        status = self.timed("hand_mine", node, math.ceil((needed - before) / amount))
                        after = self.inventory()[ore]
                        check(after > before and status["itemsCollected"] == after - before, status)
                        before = after
                    return
                except McpError as error:
                    if not any(reason in str(error) for reason in ("no mineable node or deposit within reach", "hand_mine lost reach")):
                        raise
        raise McpError(f"No reachable {ore} node near {origin}")

    def bench(self, hub):
        rows = self.call("find_buildables", {"name": "WorkBench", "near_x": hub["x"],
                         "near_y": hub["y"], "near_z": hub["z"], "radius_m": 20})["items"]
        check(rows, "HUB workshop not found", hub)
        for row in rows:
            if distance(row, hub) < 20:
                return xyz(row)
        raise McpError("No workbench at HUB")

    def make(self, item, needed, hub, bench):
        have = self.inventory()[item]
        if have >= needed:
            return
        if item in ORE:
            self.mine(item, needed, hub)
            return
        recipe_id = RECIPE[item]
        rows = self.call("list_recipes", {"item": item, "limit": 300})["items"]
        recipe = next(row for row in rows if row["recipe"] == recipe_id)
        check(recipe["unlocked"] and recipe["craftDurationSeconds"] > 0 and recipe["producers"], recipe)
        output = next(row["count"] for row in recipe["products"] if row["item"] == item)
        cycles = math.ceil((needed - have) / output)
        for ingredient in recipe["ingredients"]:
            self.make(ingredient["item"], cycles * ingredient["count"], hub, bench)
        for offset in ((0, 0), (1, 0), (-1, 0), (0, 1), (0, -1)):
            self.teleport({**bench, "x": bench["x"] + offset[0], "y": bench["y"] + offset[1]}, height=0.9)
            before = self.inventory()
            try:
                done = self.timed("hand_craft", bench, cycles, recipe_id)
            except McpError as error:
                if any(reason in str(error) for reason in ("no reachable bench", "hand_craft lost reach")):
                    continue
                raise
            after = self.inventory()
            print(f"Crafted {output * cycles} {item} at {done['secondsPerCycle']:.3g} game seconds per batch", flush=True)
            check(done["state"] == "completed" and after[item] - before[item] == output * cycles, item, done, before, after)
            for ingredient in recipe["ingredients"]:
                name = ingredient["item"]
                check(before[name] - after[name] == ingredient["count"] * cycles, name, before, after)
            return
        raise McpError(f"No reachable bench for {recipe_id} at {bench}")

    def from_zero(self):
        self.bind()
        self.call("save_game", {"name": "mcp_loop_before_fresh_verification"})
        fresh = self.new_game()
        check(not fresh["startingInventoryUsed"], fresh)
        check(self.inventory() == {"Xeno-Zapper": 1}, self.inventory())
        purities = Counter(node["purity"] for node in self.call("get_resource_nodes", {"limit": 100})["nodes"])
        check(set(purities) == {"Impure", "Normal", "Pure"}, purities)
        def dismantle_pod():
            pod = self.call("gather", {"kind": "survey"}).get("startingPod")
            if not pod:
                return {"error": "starting pod outside survey range"}
            reply = self.call("dismantle", {**pod, "name": "StartingPod", "radius_m": 10,
                              "refund_to": "player"}, allow_error=True)
            return {**reply, "pod": pod}

        dismantled = self.until(dismantle_pod, lambda row: row.get("gone"), timeout=210, interval=1.0)
        pod = dismantled["pod"]
        ore = next(line["count"] for line in dismantled["refunded"] if line["item"] == "Iron Ore")
        check(self.inventory()["Iron Ore"] == ore and ore > 0, dismantled, self.inventory())
        hub_recipe = next(row for row in self.call("list_recipes", {"item": "The HUB"})["items"]
                          if row["recipe"] == "Recipe_TradingPost_C")
        hub_cost = next(line["count"] for line in hub_recipe["ingredients"] if line["item"] == "Iron Ore")
        print(f"Starting pod dismantled for {ore} Iron Ore, HUB requires {hub_cost}", flush=True)
        self.call("save_game", {"name": "mcp_loop_before_bootstrap_mining"})
        if ore < hub_cost:
            self.mine("Iron Ore", hub_cost, pod)
            self.teleport(pod)

        hub = None
        for dx, dy in [(120, 0), (0, 120), (-120, 0), (0, -120), (140, 30)]:
            x, y = pod["x"] + dx, pod["y"] + dy
            ground = self.call("get_ground_z", {"x": x, "y": y})
            z = ground.get("groundZ_m")
            if z is None:
                continue
            args = {"query": "Build_Hub_C", "x": x, "y": y, "z": z, "charge_from": "player"}
            preview = self.call("build", {**args, "dry_run": True}, allow_error=True)
            if preview.get("valid"):
                hub = self.call("build", args)["at"]
                break
        check(hub is not None, "no valid remote HUB position", pod)
        check(self.inventory()["Iron Ore"] < hub_cost, self.inventory())
        bench = self.bench(hub)
        self.call("save_game", {"name": "mcp_loop_before_hand_craft"})
        print("Paid HUB construction verified", flush=True)

        completed = self.tier_zero(hub, bench)
        return {**completed, "worldSeconds": round(self.info()["worldTimeSeconds"] - fresh["worldTimeSeconds"], 1),
                "purities": purities, "hubDistanceFromPodMeters": round(distance(hub, pod), 1)}

    def tier_zero(self, hub, bench):
        tutorials = self.call("list_schematics", {"type": "tutorial", "limit": 30})["schematics"]
        check(len(tutorials) == 6, tutorials)
        for upgrade in tutorials:
            if upgrade["purchased"]:
                continue
            for line in upgrade["remainingCost"]:
                self.make(line["item"], line["count"], hub, bench)
            self.call("save_game", {"name": "mcp_loop_before_" + upgrade["class"]})
            args = {"schematic": upgrade["class"], "charge_from": "player"}
            result = self.until(lambda: self.call("submit_milestone", args),
                                lambda row: row.get("purchased"), timeout=180, interval=1.0)
            check(result["refundedItems"] == 0, result)
            print(upgrade["name"], result["purchased"], flush=True)
        tier_one = self.call("select_milestone", {"schematic": "Base Building"})
        check(tier_one["tier"] == 1 and tier_one["isActive"], tier_one)
        check(not self.info()["startingInventoryUsed"], self.info())
        self.call("save_game", {"name": "mcp_loop_tier0_verified"})
        return {"tiersUnlocked": [1],
                "completedTutorials": [row["class"] for row in tutorials]}

    def starter(self):
        info = self.bind()
        granted = self.call("initialize_starting_inventory")
        check({line["item"]: line["count"] for line in granted["granted"]} == KIT, granted)
        check(not info["startingInventoryUsed"] and self.info()["startingInventoryUsed"])
        refused = self.call("initialize_starting_inventory", allow_error=True)
        check("already granted" in refused.get("error", ""), refused)
        self.call("save_game", {"name": "mcp_loop_starter_verified"})
        self.call("load_game", {"name": "mcp_loop_starter_verified"})
        self.until(self.info, lambda row: row.get("worldId") != self.world and row.get("hasPawn")
                   and row["sessionName"] == SESSION and not row["inMainMenu"])
        restored = self.bind()
        check(restored["startingInventoryUsed"], restored)
        refused = self.call("initialize_starting_inventory", allow_error=True)
        check("already granted" in refused.get("error", ""), refused)
        return restored

    def discovery(self):
        tools = {entry["name"]: entry for entry in self.client.list_tools()}
        for name in ("give_item", "spawn_buildable", "unlock_schematic", "unlock_mam_tree",
                     "set_phase", "initialize_starting_inventory"):
            check(tools[name]["_meta"]["satisfactory-mcp/cheat"], name)
        for name, field, default in (
            ("wire", "charge_from", "none"),
            ("submit_milestone", "from_player_inventory", True),
            ("submit_space_elevator", "from_player_inventory", True),
            ("claim_mam_research", "finish_now", False),
        ):
            check(tools[name]["_meta"]["satisfactory-mcp/cheatArguments"][field]["default"] == default, name)
        for name in ("build", "build_many", "build_belt", "build_pipe", "wire", "submit_milestone",
                     "submit_space_elevator", "start_mam_research", "buy_sink_schematic"):
            modes = tools[name]["inputSchema"]["properties"]["charge_from"]["enum"]
            check(set(modes) >= {"player", "storage", "depot"}, name, modes)
        return {"tools": len(tools)}

    def gather(self, kind, point):
        self.bind()
        before = self.inventory()
        reply = self.call("gather", {"kind": kind, **point})
        after = self.until(self.inventory, lambda row: row != before, timeout=30)
        return {"reply": reply, "gained": after - before, "spent": before - after}

    def foliage_survey(self):
        self.bind()
        # This plant's root sits below the terrain beside the starter iron site.
        expected = {"x": -564.8201, "y": 2276.9000, "z": -38.6334}
        pioneer = {"x": -565, "y": 2278, "z": -37.25}
        self.call("teleport_player", pioneer)
        survey = self.until(lambda: self.call("gather", {"kind": "survey"}),
                            lambda row: row.get("foliage"), timeout=15)
        target = survey["foliage"]
        check(distance(target, expected) < 0.05, target, expected)

        before = self.inventory()
        self.call("teleport_player", {**pioneer, "y": 2288})
        distant = self.call("gather", {"kind": "foliage", **target}, allow_error=True)
        check(distant.get("error") and self.inventory() == before, distant)
        self.call("teleport_player", pioneer)

        reply = self.call("gather", {"kind": "foliage", **target})
        check(reply.get("requested"), reply)
        after = self.until(self.inventory, lambda row: row != before, timeout=5)
        gained = after - before
        check(gained and gained.keys() <= {"Leaves", "Wood"} and not (before - after), gained)
        remaining = self.call("gather", {"kind": "survey"}).get("foliage")
        check(remaining is None or distance(remaining, target) > 0.05, remaining)

        return {"target": target, "gained": dict(gained)}

    def wallet(self, fixture):
        """Exercise a fixture using supplied in-world coordinates and paid items."""
        self.bind()
        results = []
        for action in fixture:
            before = self.inventory()
            reply = self.call(action["tool"], action["args"], allow_error=action.get("allow_error", False))
            for field, expected in action["expect"].items():
                check(reply.get(field) == expected, action, reply)
            check(self.inventory() == before, action, "pioneer inventory changed")
            results.append(reply)
        return results


    def logistics(self, source, destination, machine, fuel_machine, input_item, output_item, fuel_item, count=1):
        """Verify all storage and machine directions with a stocked live fixture."""
        self.bind()
        moves = (
            (source, "storage", destination, "storage", input_item),
            (destination, "storage", machine, "input", input_item),
            (source, "storage", fuel_machine, "fuel", fuel_item),
            (machine, "output", source, "storage", output_item),
        )
        return self.wallet([
            {"tool": "transfer_items",
             "args": {"from": {**start, "slot": from_slot}, "to": {**end, "slot": to_slot},
                      "item": item, "count": count},
             "expect": {"moved": count}}
            for start, from_slot, end, to_slot, item in moves
        ])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scenario", choices=["from-zero", "starter", "discovery", "gather", "foliage-survey", "wallet", "logistics"])
    parser.add_argument("--url", default=DEFAULT_MCP_URL)
    parser.add_argument("--fixture", help="JSON fixture for gather, wallet or logistics")
    args = parser.parse_args()
    scenario = Scenario(McpClient(args.url))
    try:
        if args.scenario in {"wallet", "gather", "logistics"}:
            if not args.fixture:
                parser.error("--fixture is required for wallet and gather")
            with open(args.fixture) as stream:
                fixture = json.load(stream)
            if args.scenario == "wallet":
                output = scenario.wallet(fixture)
            else:
                output = getattr(scenario, args.scenario)(**fixture)
        else:
            output = getattr(scenario, args.scenario.replace("-", "_"))()
        print(json.dumps(output, indent=2))
        return 0
    except (McpError, TimeoutError, OSError) as exc:
        print(exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
