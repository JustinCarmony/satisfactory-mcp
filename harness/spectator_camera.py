#!/usr/bin/env python3
"""Verify the spectator viewport and save reload in the disposable MCP Loop Test session."""

import argparse
import base64
from pathlib import Path

from legit_play import Scenario, check, distance, xyz
from runner import DEFAULT_MCP_URL, McpClient


def screenshot(scenario, evidence, filename, tool="screenshot", **kwargs):
    state, images, error = scenario.client.call_raw(
        tool, {"format": "jpeg", "max_width": 960, **kwargs},
    )
    check(not error and len(images) == 1, state)
    if tool == "screenshot":
        check(state["source"] == "viewport", state)
    path = evidence / filename
    path.write_bytes(base64.b64decode(images[0]["data"], validate=True))
    print(f"{path} {state['camera']}", flush=True)
    return state["camera"]


def idle(scenario):
    def ready(state):
        return state["available"] and state["idleSeconds"] >= state["requiredIdleSeconds"]

    state = scenario.call("get_camera_state")
    if not ready(state):
        print(f"Waiting for local idle interval of {state['requiredIdleSeconds']:g}s", flush=True)
    return scenario.until(
        lambda: scenario.call("get_camera_state"), ready,
        timeout=state["requiredIdleSeconds"] + 30, interval=0.5,
    )


def verify(scenario, evidence, save):
    initial_world = scenario.bind()
    idle(scenario)
    pioneer = scenario.call("get_player_state", {"verbose": True})
    inventory = scenario.inventory()
    here = xyz(pioneer["positionMeters"])
    args = {
        "pos": {"x": here["x"] - 9, "y": here["y"] - 5, "z": here["z"] + 7},
        "look_at": here, "fov": 72, "lerp_s": 3,
    }
    evidence.mkdir(parents=True, exist_ok=True)

    listing = {tool["name"] for tool in scenario.client.list_tools()}
    check({"set_spectator_camera", "follow_camera", "release_camera", "get_camera_state"} <= listing)
    invalid = scenario.call("set_spectator_camera", {**args, "rotation": {"pitch": 0, "yaw": 0}}, allow_error=True)
    check("exactly one" in invalid.get("error", ""), invalid)

    before = screenshot(scenario, evidence, "01-pioneer-before.jpg")
    try:
        started = scenario.call("set_spectator_camera", args)
        check(started["active"] and started["mode"] == "fixed" and not started["yielded"], started)
        check(distance(started["camera"], before) < 1.0, started, before)
        scenario.until(lambda: scenario.call("get_camera_state"),
                       lambda state: state["active"] and distance(state["camera"], args["pos"]) < 0.12,
                       timeout=8)
        fixed = screenshot(scenario, evidence, "02-fixed-viewport.jpg")
        check(distance(fixed, args["pos"]) < 0.15 and distance(fixed, before) > 5.0, fixed, before)
        check(abs(fixed["fov"] - args["fov"]) < 0.2, fixed)
        check((evidence / "01-pioneer-before.jpg").read_bytes() != (evidence / "02-fixed-viewport.jpg").read_bytes())

        capture = screenshot(
            scenario, evidence, "03-independent-capture.jpg", "capture_view",
            x=here["x"], y=here["y"], z=here["z"], mode="top_down",
            height_m=35, span_m=55, width=960, height=540,
        )
        check(capture["z"] > fixed["z"] + 20, capture, fixed)
        check(distance(scenario.call("get_camera_state")["camera"], fixed) < 0.15)

        name = "Spectator Camera Fixture"
        test_worker = scenario.call("spawn_worker", {"name": name})
        check(test_worker["name"] == name, test_worker)
        workers = scenario.call("list_workers", {"verbose": True})["workers"]
        worker = next(row for row in workers if row["name"] == name)
        offset = {"x": -7, "y": -4, "z": 8}
        followed = scenario.call("follow_camera", {"target": name, "offset": offset, "lerp_s": 1})
        check(followed["mode"] == "follow", followed)

        def wait_for_follow(point):
            expected = {axis: point[axis] + offset[axis] for axis in offset}
            scenario.until(lambda: scenario.call("get_camera_state"),
                           lambda state: state["active"] and distance(state["camera"], expected) < 0.15,
                           timeout=8)

        wait_for_follow(worker)
        jump = {**xyz(worker), "x": worker["x"] - 6, "y": worker["y"] + 8}
        scenario.call("worker_move", {"worker": name, **jump, "mode": "jump"})
        wait_for_follow(jump)
        screenshot(scenario, evidence, "04-follow-viewport.jpg")

        for _ in range(2):
            check(not scenario.call("release_camera")["active"])
        released = screenshot(scenario, evidence, "05-pioneer-restored.jpg")
        check(distance(released, before) < 0.15, released, before)
        for field in ("yaw", "pitch", "fov"):
            check(abs(released[field] - before[field]) < 0.2, released, before)
        after = scenario.call("get_player_state", {"verbose": True})
        check(distance(here, after["positionMeters"]) < 0.12, pioneer, after)
        check(abs(pioneer["yawDegrees"] - after["yawDegrees"]) < 0.1, pioneer, after)
        check(scenario.inventory() == inventory)
        check(scenario.info()["advancedGameSettingsEnabled"] == initial_world["advancedGameSettingsEnabled"])

        rotated = scenario.call("set_spectator_camera", {
            "pos": args["pos"], "rotation": {"yaw": 90, "pitch": -25}, "lerp_s": 0,
        })
        check(rotated["active"] and abs(rotated["camera"]["yaw"] - 90) < 0.1, rotated)
        scenario.call("load_game", {"name": save, "wait": True})
        reloaded = scenario.bind()
        check(reloaded["worldId"] != initial_world["worldId"], reloaded)
        state = scenario.call("get_camera_state")
        check(not state["active"], state)
        refused = scenario.call("set_spectator_camera", args, allow_error=True)
        check(refused.get("error") == "local_player_not_idle", refused)
        print("Viewport, off-screen capture, tracking, release, unchanged pioneer and reload passed.")
    finally:
        # The guard also prevents cleanup from touching an unrelated session.
        scenario.call("release_camera")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--save", required=True, help="Name of the already loaded MCP Loop Test save to reload")
    parser.add_argument("--evidence", type=Path, required=True)
    parser.add_argument("--url", default=DEFAULT_MCP_URL)
    args = parser.parse_args()
    client = McpClient(args.url)
    verify(Scenario(client), args.evidence.resolve(), args.save)


if __name__ == "__main__":
    main()
