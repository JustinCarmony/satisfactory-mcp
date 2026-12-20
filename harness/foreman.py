#!/usr/bin/env python3
"""Live acceptance for foreman tools. Use only the MCP Loop Test session."""

import argparse
from collections import Counter
import json
import re

from legit_play import check, xyz
from runner import DEFAULT_MCP_URL, McpClient
from worker_bodies import NAMES, WorkerScenario


class ForemanScenario(WorkerScenario):
    def queue_status(self, name):
        return self.workers()[name]

    def storage(self, point):
        near = {f"near_{axis}": coordinate for axis, coordinate in xyz(point).items()}
        result = self.call("list_storages", {**near, "radius_m": 1, "include_empty": True})
        check(len(result["storages"]) == 1, result)
        return Counter({row["item"]: row["count"] for row in result["storages"][0]["items"]})

    def queue(self, node, mining_body, bench, crafting_body, storage, storage_body, worker=NAMES[0]):
        self.bind()
        baseline = self.pioneer()
        initial = self.worker_inventory(worker)
        before = self.storage(storage)
        jobs = [
            {"type": "move", **xyz(mining_body), "mode": "jump"},
            {"type": "mine", **xyz(node), "until": {"count": 4}},
            {"type": "move", **xyz(crafting_body), "mode": "jump"},
            {"type": "craft", **xyz(bench), "recipe": "Recipe_IngotIron_C", "count": 3},
            {"type": "move", **xyz(storage_body), "mode": "jump"},
            {"type": "deposit", "endpoint": {**xyz(storage), "slot": "storage"},
             "item": "Iron Ingot", "count": 3},
            {"type": "wait", "seconds": 1},
        ]
        rejected = self.call("worker_queue", {"worker": worker, "jobs": [{"type": "unknown"}]}, allow_error=True)
        check(rejected.get("error"), rejected)
        start = self.call("worker_queue", {"worker": worker, "jobs": jobs, "mode": "replace", "repeat": 2})
        check(start["queueLength"] == len(jobs), start)
        done = self.until(lambda: self.queue_status(worker),
                          lambda row: not row["queueLength"] or row["queuePaused"], timeout=90)
        check(not done["queuePaused"] and done["queueLength"] == 0, done)
        check(self.storage(storage)["Iron Ingot"] - before["Iron Ingot"] == 6, before, done)
        ore_delta = self.worker_inventory(worker)["Iron Ore"] - initial["Iron Ore"]
        check(2 <= ore_delta <= 6, ore_delta, done)
        self.unchanged_pioneer(baseline)
        self.call("worker_queue", {"worker": worker, "jobs": [
            {"type": "move", **xyz(crafting_body), "mode": "jump"},
            {"type": "wait", "seconds": 5},
            {"type": "craft", **xyz(bench), "recipe": "Recipe_IngotIron_C", "count": 1},
        ], "mode": "replace"})
        self.until(lambda: self.queue_status(worker), lambda row: row.get("task") == "Waiting", timeout=10)
        saved = self.call("save_game", {"name": "mcp_loop_foreman_queue_in_flight"})["saveName"]
        self.call("load_game", {"name": saved, "session": "MCP Loop Test"})
        self.until(self.info, lambda info: info.get("worldId") != self.world and info.get("hasPawn")
                   and info.get("sessionName") == "MCP Loop Test", timeout=180)
        self.bind()
        finished = self.until(lambda: self.queue_status(worker),
                              lambda row: not row["queueLength"] or row["queuePaused"], timeout=30)
        check(not finished["queuePaused"] and self.worker_inventory(worker)["Iron Ingot"] == initial["Iron Ingot"] + 1,
              finished)
        failed = self.call("worker_queue", {"worker": worker, "jobs": [{"type": "withdraw",
            "endpoint": {"slot": "storage", "x": 0, "y": 0, "z": 0},
            "item": "Iron Ingot", "count": "all"}]})
        check(failed["queueLength"] == 1, failed)
        paused = self.until(lambda: self.queue_status(worker), lambda row: row["queuePaused"], timeout=10)
        check(paused["queueLength"] == 1 and paused.get("lastError"), paused)
        self.call("worker_queue", {"worker": worker, "mode": "replace", "jobs": []})
        stocked = self.storage(storage)["Iron Ingot"]
        carried = self.worker_inventory(worker)["Iron Ingot"]
        self.call("worker_queue", {"worker": worker, "mode": "replace", "jobs": [
            {"type": "move", **xyz(storage_body), "mode": "jump"},
            {"type": "withdraw", "endpoint": {**xyz(storage), "slot": "storage"},
             "item": "Iron Ingot", "count": "all"},
        ]})
        withdraw = self.until(lambda: self.queue_status(worker),
                              lambda row: not row["queueLength"] or row["queuePaused"], timeout=10)
        check(not withdraw["queuePaused"] and self.storage(storage)["Iron Ingot"] == 0
              and self.worker_inventory(worker)["Iron Ingot"] == stocked + carried, withdraw)
        forever = self.call("worker_queue", {"worker": worker, "mode": "replace", "repeat": "forever",
                                             "jobs": [{"type": "wait", "seconds": 0.3}]})
        check(forever["queueRepeat"] == -1 and forever["queueLength"] == 1, forever)
        self.until(lambda: self.queue_status(worker), lambda row: row.get("task") == "Waiting", timeout=10)
        self.call("worker_queue", {"worker": worker, "mode": "replace", "jobs": []})
        self.unchanged_pioneer(baseline)
        return {"repeated": done, "restored": finished, "paused": paused, "withdrewAll": stocked}

    def compact(self):
        self.bind()
        default = self.call("list_workers")
        verbose = self.call("list_workers", {"verbose": True})
        rows = default["workers"]
        check(rows and verbose["workers"], default, verbose)
        for compact, full in zip(rows, verbose["workers"], strict=True):
            check(all(abs(compact[axis] - full[axis]) < 0.051 for axis in "xyz"), compact, full)
            check(all(abs(compact[axis] * 10 - round(compact[axis] * 10)) < 0.0001 for axis in "xyz"), compact)
            check("lastError" not in compact and "lastError" in full, compact, full)
        wire = self.client._post({"jsonrpc": "2.0", "id": 1, "method": "tools/call",
                                  "params": {"name": "list_workers", "arguments": {}}})
        text = wire["result"]["content"][0]["text"]
        check(not re.search(r'"[xyz]":-?\d+\.\d{2,}', text), text)
        progress = self.call("factory_overview")
        check(progress.get("production") and progress.get("progression")
              and {"circuits", "generators", "storageTotals"} <= progress.keys(), progress.keys())
        return {"compactedWorkers": len(rows), "productionGroups": len(progress["production"])}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scenario", choices=("queue", "compact", "actions"))
    parser.add_argument("--fixture")
    parser.add_argument("--url", default=DEFAULT_MCP_URL)
    args = parser.parse_args()
    fixture = {}
    if args.fixture:
        with open(args.fixture) as stream:
            fixture = json.load(stream)
    scenario = ForemanScenario(McpClient(args.url))
    print(json.dumps(getattr(scenario, args.scenario)(**fixture), indent=2))


if __name__ == "__main__":
    main()
