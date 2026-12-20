#!/usr/bin/env python3
"""Live worker acceptance scenarios, confined to MCP Loop Test."""

from __future__ import annotations

import argparse
from collections import Counter
import json

from legit_play import Scenario, check, distance, xyz
from runner import DEFAULT_MCP_URL, McpClient


NAMES = ("MCP Worker Alpha", "MCP Worker Beta")


class WorkerScenario(Scenario):
    def workers(self):
        return {row["name"]: row for row in self.call("list_workers", {"verbose": True})["workers"]}

    def visible(self, rows):
        return len(rows) == len(NAMES) and all(
            row["hasPioneerMesh"] and row["hasPioneerHelmet"] and row["pioneerAnimation"] != "None"
            and row["hasMapMarker"] and row["marker"]["shownInCompass"]
            and row["marker"]["name"] == name and row["marker"]["icon"] not in ("", "None")
            and row["marker"]["compassMaterial"] not in ("", "None")
            and distance(row, row["marker"]) < 0.10
            for name, row in rows.items()
        )

    def worker_inventory(self, name):
        return Counter({row["item"]: row["count"] for row in self.workers()[name]["inventory"]})

    def pioneer(self):
        state = self.call("get_player_state", {"verbose": True})
        return self.inventory(), state["positionMeters"], state["yawDegrees"]

    def unchanged_pioneer(self, original):
        inventory, position, yaw = self.pioneer()
        check(inventory == original[0] and distance(position, original[1]) <= 0.12
              and abs(yaw - original[2]) <= 0.1, original, (inventory, position, yaw))

    def jump(self, name, point):
        result = self.call("worker_move", {"worker": name, **xyz(point), "mode": "jump", "verbose": True})
        check(result["state"] == "arrived" and result["travelSeconds"] == 0 and distance(result, point) < 0.05, result)
        return result

    def parallel(self, tool, targets, cycles, **extra):
        since = self.info()["worldTimeSeconds"]
        starts = [
            self.call(tool, {"worker": name, **xyz(target), "cycles": cycles, **extra})
            for name, target in zip(NAMES, targets, strict=True)
        ]
        check(all(row["state"] == "running" and row["completedCycles"] == 0 for row in starts), starts)
        rows = self.workers()
        task = {"hand_mine": "Mining", "hand_craft": "Crafting"}[tool]
        check(all(rows[name]["task"] == task for name in NAMES), rows)
        denied = self.call("worker_move", {"worker": NAMES[0], **xyz(targets[0]), "mode": "jump"}, allow_error=True)
        check("already" in denied.get("error", ""), denied)

        def statuses():
            return [self.call(tool, {"worker": name, "action": "status"}) for name in NAMES]

        soon = statuses()
        check(all(row["state"] == "running" for row in soon), soon)
        expected = starts[0]["secondsPerCycle"] * cycles
        rows = self.until(statuses, lambda latest: all(r["state"] == "completed" for r in latest), timeout=expected + 15)
        elapsed = self.info()["worldTimeSeconds"] - since
        check(all(row["completedCycles"] == cycles for row in rows) and expected - 0.1 <= elapsed <= expected + 1.5, rows, elapsed)
        return {"elapsedWorldSeconds": elapsed, "jobs": rows}

    def bodies(self, mining_bodies, nodes, crafting_bodies, benches, walk_target, ore="Iron Ore", ingot="Iron Ingot",
               spawn_positions=None):
        build = self.bind()
        self.call("save_game", {"name": "mcp_loop_before_worker_bodies"})
        original = self.pioneer()
        check(not self.workers(), "Start with a test save that has no workers")
        for name, at in zip(NAMES, spawn_positions or mining_bodies, strict=True):
            result = self.call("spawn_worker", {"name": name, **xyz(at)})
            check(not result["inventory"] and result["name"] == name, result)
        for name, point in zip(NAMES, mining_bodies, strict=True):
            self.jump(name, point)
        labels = self.until(self.workers, self.visible, timeout=10)
        check(len({row["color"] for row in labels.values()}) == len(NAMES), labels)
        check(all(row["icon"] == "person" for row in labels.values()), labels)
        check(self.call("spawn_worker", {"name": NAMES[0].lower()}, allow_error=True).get("error"))
        check(distance(mining_bodies[0], original[1]) > 8 and distance(crafting_bodies[0], original[1]) > 8)
        far = self.call("hand_mine", {"worker": NAMES[0], **xyz(benches[0])}, allow_error=True)
        check(far.get("error"), far)
        mining = self.parallel("hand_mine", nodes, 5)
        for name, job in zip(NAMES, mining["jobs"], strict=True):
            check(self.worker_inventory(name)[ore] == job["itemsCollected"] and job["itemsCollected"] >= 5, job)
        if spawn_positions:
            self.jump(NAMES[0], spawn_positions[0])
        started = self.call("worker_move", {"worker": NAMES[0], **xyz(walk_target)})
        check(started["state"] == "running" and started["runSpeedMps"] > 0, started)
        walked = self.until(lambda: self.call("worker_move", {"worker": NAMES[0], "action": "status"}),
                            lambda row: row["state"] != "running", timeout=20)
        check(walked["state"] == "arrived" and walked["travelSeconds"] > 0
              and distance(walked, walk_target) <= 0.25, walked)
        elevated = {**xyz(walked), "z": walked["z"] + 1.0}
        self.call("worker_move", {"worker": NAMES[0], **elevated})
        wrong_floor = self.until(lambda: self.call("worker_move", {"worker": NAMES[0], "action": "status"}),
                                 lambda row: row["state"] != "running", timeout=5)
        check(wrong_floor["state"] == "blocked", wrong_floor)
        for name, point in zip(NAMES, crafting_bodies, strict=True):
            self.jump(name, point)
        self.until(self.workers, self.visible, timeout=10)
        crafting = self.parallel("hand_craft", benches, 5, recipe="Recipe_IngotIron_C")
        check(all(self.worker_inventory(name)[ingot] >= 5 for name in NAMES), self.workers())
        self.call("set_worker_status", {"worker": NAMES[0], "text": "Watching the factory", "icon": "build"})
        invalid = self.call("set_worker_status", {"worker": NAMES[0], "icon": "unknown"}, allow_error=True)
        check("valid icons" in invalid.get("error", ""), invalid)
        self.unchanged_pioneer(original)
        before = self.workers()
        save = "mcp_loop_worker_persistence"
        self.call("save_game", {"name": save})
        self.call("load_game", {"name": save, "session": "MCP Loop Test"})
        self.until(self.info, lambda row: row.get("worldId") != self.world and row.get("hasPawn")
                   and row["sessionName"] == "MCP Loop Test" and not row["inMainMenu"], timeout=180)
        self.bind()
        after = self.until(self.workers, self.visible)
        for name in NAMES:
            check(distance(before[name], after[name]) < 0.05 and before[name]["inventory"] == after[name]["inventory"]
                  and before[name]["status"] == after[name]["status"] and after[name]["task"] == ""
                  and before[name]["color"] == after[name]["color"]
                  and after[name]["icon"] == ("build" if name == NAMES[0] else "person"), before, after)
        self.unchanged_pioneer(original)
        return {"modBuildTime": build["modBuildTime"], "mining": mining, "crafting": crafting,
                "walk": walked, "wrongFloor": wrong_floor, "markers": labels, "persisted": after}

    def actions(self, actions):
        """Run additional live checks against the bodies left by the bodies scenario."""
        info = self.bind()
        original = self.pioneer()
        rows = []
        for step in actions:
            tool, args = step["tool"], step.get("args", {})
            self.call("save_game", {"name": f"mcp_loop_worker_before_step_{len(rows)}"})
            result = self.call(tool, args, allow_error=step.get("allow_error", False))
            if "poll" in step:
                poll = step["poll"]
                result = self.until(lambda: self.call(tool, poll["args"]),
                                    lambda row: row.get("state") == poll["state"])
            for field, expected in step.get("expect", {}).items():
                check(result.get(field) == expected, step, result)
            self.unchanged_pioneer(original)
            rows.append(result)
        return {"modBuildTime": info["modBuildTime"], "actions": rows, "workers": self.workers()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scenario", choices=("bodies", "actions"))
    parser.add_argument("--fixture", required=True)
    parser.add_argument("--url", default=DEFAULT_MCP_URL)
    args = parser.parse_args()
    with open(args.fixture) as stream:
        fixture = json.load(stream)
    scenario = WorkerScenario(McpClient(args.url))
    print(json.dumps(getattr(scenario, args.scenario)(**fixture), indent=2))


if __name__ == "__main__":
    main()
