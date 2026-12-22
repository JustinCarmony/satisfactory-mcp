#!/usr/bin/env python3
"""Minimal live check for power_check pagination/subtotals and factory_overview powerStorage.

Use only in MCP Loop Test (and quit without saving) or pass --readonly to inspect an existing world.
"""

import argparse
import json
import time

from legit_play import Scenario, check
from runner import DEFAULT_MCP_URL, McpClient


def run_readonly(client, near_x, near_y, near_z, radius_m):
    def call(tool, params=None):
        reply = client.call(tool, params or {})
        check("error" not in reply, f"{tool} failed: {reply}")
        return reply

    pw_all = call("power_check", {"near_x": near_x, "near_y": near_y, "radius_m": radius_m})
    for key in ("limit", "offset", "totalMatched", "returned", "truncated",
                "generatorsTotal", "generatorsReturned", "generatorsTruncated",
                "consumersTotal", "consumersReturned", "consumersTruncated",
                "byType", "generators", "powerConsumers"):
        check(key in pw_all, f"missing {key} in power_check: {pw_all.keys()}")
    check(pw_all["totalMatched"] == pw_all["generatorsTotal"] + pw_all["consumersTotal"], pw_all)
    check(pw_all["returned"] == len(pw_all["generators"]) + len(pw_all["powerConsumers"]), pw_all)
    check(sum(row["count"] for row in pw_all["byType"]) == pw_all["generatorsTotal"], pw_all["byType"])

    pw_small = call("power_check", {"near_x": near_x, "near_y": near_y, "radius_m": radius_m, "limit": 2, "offset": 0})
    check(pw_small["limit"] == 2 and pw_small["offset"] == 0, pw_small)
    check(pw_small["generatorsTotal"] == pw_all["generatorsTotal"], pw_small)
    check(pw_small["byType"] == pw_all["byType"], "byType must aggregate over all matches, not just page")
    if pw_all["generatorsTotal"] > 2 or pw_all["consumersTotal"] > 2:
        check(pw_small["truncated"] is True and pw_small.get("nextOffset") == 2, pw_small)

    ov = call("factory_overview", {"near": {"x": near_x, "y": near_y, "z": near_z}, "radius_m": radius_m})
    check("circuits" in ov, ov.keys())
    return {
        "power_check": {
            "totalMatched": pw_all["totalMatched"],
            "returned": pw_all["returned"],
            "truncated": pw_all["truncated"],
            "generatorsTotal": pw_all["generatorsTotal"],
            "consumersTotal": pw_all["consumersTotal"],
            "byType": pw_all["byType"],
        },
        "circuits": ov["circuits"],
    }


def run_test_session(client):
    scenario = Scenario(client)
    scenario.bind()

    def call(tool, params=None):
        reply = scenario.call(tool, params or {})
        check("error" not in reply, f"{tool} failed: {reply}")
        return reply

    # 1. Confirm existing circuits without storage cleanly omit powerStorage.
    before_ov = call("factory_overview")
    for c in before_ov.get("circuits", []):
        check("powerStorage" not in c, f"unexpected powerStorage on circuit without storage: {c}")

    # 2. Spawn 8 Biomass Burners (5 fueled, 3 empty) + 2 Power Storages + 1 Power Pole wired together
    #    at a clean offset from the pioneer. Never save this test session!
    player = call("get_player_state")
    loc = player["positionMeters"]
    px, py = loc["x"] + 25.0, loc["y"] + 25.0
    gz = call("get_ground_z", {"x": px, "y": py})["groundZ_m"]

    call("give_item", {"item": "Leaves", "count": 500})
    pole_a = {"x": px, "y": py, "z": gz}
    pole_b = {"x": px + 16.0, "y": py + 12.0, "z": gz}
    call("spawn_buildable", {"query": "Build_PowerPoleMk3_C", **pole_a})
    call("spawn_buildable", {"query": "Build_PowerPoleMk3_C", **pole_b})
    call("wire", {"x1": pole_a["x"], "y1": pole_a["y"], "z1": pole_a["z"],
                  "x2": pole_b["x"], "y2": pole_b["y"], "z2": pole_b["z"], "r1": 4, "r2": 4})

    for idx in range(8):
        pt = {"x": px + 8.0 + (idx % 4) * 8.0, "y": py + (idx // 4) * 10.0, "z": gz}
        pole = pole_a if idx < 4 else pole_b
        call("spawn_buildable", {"query": "Build_GeneratorBiomass_Automated_C", **pt})
        call("wire", {"x1": pole["x"], "y1": pole["y"], "z1": pole["z"],
                      "x2": pt["x"], "y2": pt["y"], "z2": pt["z"], "r1": 4, "r2": 6})
        if idx < 5:
            call("transfer_machine_item", {**pt, "radius_m": 4, "slot": "fuel",
                                           "item": "Leaves", "count": 50, "charge_from": "player"})

    # Far pole + Constructor on the same circuit, outside the Power Storage coordinates,
    # to confirm scoped `near` overview still returns circuit-wide powerStorage.
    far_pole = {"x": px - 30.0, "y": py, "z": gz}
    call("spawn_buildable", {"query": "Build_PowerPoleMk1_C", **far_pole})
    call("wire", {"x1": pole_a["x"], "y1": pole_a["y"], "z1": pole_a["z"],
                  "x2": far_pole["x"], "y2": far_pole["y"], "z2": far_pole["z"], "r1": 4, "r2": 4})

    far_machine = {"x": px - 36.0, "y": py, "z": gz}
    call("spawn_buildable", {"query": "Build_ConstructorMk1_C", **far_machine})
    call("wire", {"x1": far_pole["x"], "y1": far_pole["y"], "z1": far_pole["z"],
                  "x2": far_machine["x"], "y2": far_machine["y"], "z2": far_machine["z"], "r1": 4, "r2": 6})

    # Two Power Storages wired to pole_a / pole_b (outside far_machine's 10m radius).
    for idx, pole in enumerate((pole_a, pole_b)):
        st_pt = {"x": px, "y": py + 12.0 + idx * 8.0, "z": gz}
        call("spawn_buildable", {"query": "Build_PowerStorageMk1_C", **st_pt})
        call("wire", {"x1": pole["x"], "y1": pole["y"], "z1": pole["z"],
                      "x2": st_pt["x"], "y2": st_pt["y"], "z2": st_pt["z"], "r1": 4, "r2": 6})

    time.sleep(1.5)  # let power circuit tick batteries

    # 3. Verify power_check pagination + byType subtotals across all 8 generators.
    page1 = call("power_check", {"near_x": px + 16.0, "near_y": py + 5.0, "radius_m": 30, "limit": 5, "offset": 0})
    check(page1["generatorsTotal"] >= 8, page1)
    check(page1["generatorsReturned"] == 5 and page1["generatorsTruncated"] is True, page1)
    check(page1["truncated"] is True and page1.get("nextOffset") == 5, page1)
    bio_row = next((r for r in page1["byType"] if r["class"] == "Build_GeneratorBiomass_Automated_C"), None)
    check(bio_row and bio_row["count"] == 8 and bio_row["fueled"] == 5, page1["byType"])

    page2 = call("power_check", {"near_x": px + 16.0, "near_y": py + 5.0, "radius_m": 30, "limit": 5, "offset": 5})
    check(page2["generatorsReturned"] == page1["generatorsTotal"] - 5, page2)
    check(page2["generatorsTruncated"] is False, page2)
    check(page2["byType"] == page1["byType"], (page1["byType"], page2["byType"]))

    full = call("power_check", {"near_x": px + 16.0, "near_y": py + 5.0, "radius_m": 30})
    check(full["limit"] == 50 and full["generatorsReturned"] == full["generatorsTotal"], full)
    check(full["generatorsTruncated"] is False, full)

    past = call("power_check", {"near_x": px + 16.0, "near_y": py + 5.0, "radius_m": 30, "limit": 5, "offset": 500})
    check(past["returned"] == 0 and past["truncated"] is False and past["generatorsTotal"] == full["generatorsTotal"], past)

    # 4. Verify factory_overview per-circuit powerStorage both globally and when `near` excludes the batteries.
    scoped_ov = call("factory_overview", {"near": far_machine, "radius_m": 10})
    check(len(scoped_ov["circuits"]) == 1, scoped_ov["circuits"])
    ps = scoped_ov["circuits"][0].get("powerStorage")
    check(ps is not None, scoped_ov["circuits"])
    check(ps["units"] == 2 and ps["capacityMWh"] == 200.0, ps)
    check(ps["storedMWh"] >= 0.0 and 0.0 <= ps["percentFull"] <= 100.0, ps)
    check("netChargeMW" in ps, ps)

    # Also verify Power Storage actors are not dumped into production groups.
    full_ov = call("factory_overview")
    check(all(g["group"] != "Build_PowerStorageMk1_C" for g in full_ov.get("production", [])),
          "Build_PowerStorageMk1_C should not bloat production groups")
    return {
        "power_check_page1_byType": page1["byType"],
        "power_check_totals": {
            "totalMatched": full["totalMatched"],
            "generatorsTotal": full["generatorsTotal"],
            "consumersTotal": full["consumersTotal"],
        },
        "scoped_circuit": scoped_ov["circuits"][0],
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", default=DEFAULT_MCP_URL)
    parser.add_argument("--readonly", action="store_true")
    parser.add_argument("--near-x", type=float, default=-690.0)
    parser.add_argument("--near-y", type=float, default=380.0)
    parser.add_argument("--near-z", type=float, default=200.0)
    parser.add_argument("--radius-m", type=float, default=400.0)
    args = parser.parse_args()
    client = McpClient(args.url)
    if args.readonly:
        out = run_readonly(client, args.near_x, args.near_y, args.near_z, args.radius_m)
    else:
        out = run_test_session(client)
    print(json.dumps(out, indent=2))


if __name__ == "__main__":
    main()
