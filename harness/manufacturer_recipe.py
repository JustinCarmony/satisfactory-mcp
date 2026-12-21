#!/usr/bin/env python3
"""Verify safe manufacturer recipe assignment in MCP Loop Test."""

import argparse
from collections import Counter

from legit_play import Scenario, check, xyz
from runner import DEFAULT_MCP_URL, McpClient


def verify(scenario, point):
    scenario.bind()
    scenario.call("unlock_schematic", {"schematic": "Industrial Manufacturing"})
    spawned = scenario.call("spawn_buildable", {**point, "query": "Build_ManufacturerMk1_C"})
    check(spawned["spawned"] == "Build_ManufacturerMk1_C", spawned)
    at = {**xyz(spawned["at"]), "radius_m": 1}
    recipe = "Recipe_SpaceElevatorPart_5_C"
    selection = {**at, "recipe": recipe}
    near = {f"near_{axis}": coordinate for axis, coordinate in xyz(at).items()}

    def machine():
        result = scenario.call("get_machine_status", {
            **near, "class": spawned["spawned"], "radius_m": 1, "include_inventory": True,
        })
        check(len(result["machines"]) == 1, result)
        return result["machines"][0]

    def stock(slot, item, count, deposit):
        if deposit:
            scenario.call("give_item", {"item": item, "count": count, "reason": "recipe test fixture"})
        reply = scenario.call("transfer_machine_item", {
            **at, "slot": slot, "item": item, "count": count, "to_machine": deposit,
        })
        check(reply["moved"] == count, reply)

    def inventory(state, field):
        counts = Counter()
        for row in state[field]:
            counts[row["item"]] += row["count"]
        return counts

    def refused(args):
        reply = scenario.call("set_recipe", args, allow_error=True)
        check("empty machine input and output inventories" in reply.get("error", ""), reply)

    stock("input", "Automated Wiring", 20, True)
    refused(selection)
    state = machine()
    check(not state.get("recipe") and inventory(state, "inputInventory") == {"Automated Wiring": 20}, state)

    stock("input", "Automated Wiring", 20, False)
    check(scenario.call("set_recipe", selection)["recipe"] == recipe, selection)
    stock("input", "Heavy Modular Frame", 2, True)
    check(scenario.call("set_recipe", selection)["recipe"] == recipe, selection)
    state = machine()
    check(state["recipe"] == recipe and inventory(state, "inputInventory") == {"Heavy Modular Frame": 2}, state)

    stock("input", "Heavy Modular Frame", 2, False)
    stock("output", "Adaptive Control Unit", 1, True)
    change = {**at, "recipe": "Recipe_SpaceElevatorPart_4_C"}
    refused(change)
    state = machine()
    check(state["recipe"] == recipe and inventory(state, "outputInventory") == {"Adaptive Control Unit": 1}, state)
    stock("output", "Adaptive Control Unit", 1, False)
    check(scenario.call("set_recipe", change)["recipe"] == change["recipe"], change)
    check(machine()["recipe"] == change["recipe"], change)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("x", type=float)
    parser.add_argument("y", type=float)
    parser.add_argument("z", type=float)
    parser.add_argument("--url", default=DEFAULT_MCP_URL)
    args = parser.parse_args()
    verify(Scenario(McpClient(args.url)), xyz(vars(args)))
    print("Manufacturer recipe assignment passed.")


if __name__ == "__main__":
    main()
