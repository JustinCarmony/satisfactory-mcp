#!/usr/bin/env python3
"""Advance the Factory First campaign and write checkpointed game receipts."""

import argparse
import base64
from contextlib import contextmanager, nullcontext
from datetime import datetime
import fcntl
import json
import os
import math
import pathlib
import sys
import tempfile
import time
import uuid
from zoneinfo import ZoneInfo

from runner import McpClient, McpError, ground_z, inv_counts, inventory_item_count, machine_status_at, parse_capabilities, topo_sort

SESSION = "MCP Factory First"
CLEAN = "factory_first_clean"
GRAPH = pathlib.Path(__file__).with_name("factory_first_capabilities.yaml")
STATE_DIR = pathlib.Path(os.environ.get("XDG_STATE_HOME") or pathlib.Path.home() / ".local/state") / "satisfactory-factory-first"
STARTER_NODES = {"landing", "site_survey", "starter_supply"}
KIT = {
    "Iron Plate": 550, "Iron Rod": 400, "Wire": 400, "Cable": 120, "Concrete": 450,
    "Reinforced Iron Plate": 20, "Rotor": 4, "Portable Miner": 3, "Iron Ore": 20,
}
FUEL = "Biomass"
FUEL_PER_CONTAINER = 2500
ROD_STOCKPILE_FUEL = 80
PART_ASSEMBLY = "Schematic_2-1_C"
HUB = (-776.0, 2202.0)
CACHE_SITES = ((-800.0, 2179.0), (-790.0, 2179.0))
SCOPED_SCENARIOS = {
    "bootstrap_courtyard_plates", "bootstrap_courtyard_rotors",
    "refill_campaign_supply",
}
MUTATIONS = {
    "build", "build_belt", "wire", "transfer_machine_item", "set_recipe", "reset_power_fuse",
    "configure_machine", "select_milestone", "submit_milestone", "save_game",
}


def point(x, y, z):
    return {"x": x, "y": y, "z": z}


def write_json(path, data):
    with tempfile.NamedTemporaryFile(mode="w", dir=path.parent, encoding="utf-8", delete=False) as file:
        json.dump(data, file, indent=2)
        file.write("\n")
        temporary = pathlib.Path(file.name)
    try:
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8")) if path.exists() else {}


def campaign_status(nodes, receipts, attempt, paused):
    ordered = topo_sort(nodes, {node["id"] for node in nodes})
    passed = {key for key, row in receipts.items() if row.get("session") == SESSION}
    unresolved = attempt if attempt and receipts.get(attempt["node"], {}).get("attemptId") != attempt["id"] else None
    remaining = [node for node in ordered if node["id"] not in passed]
    ready = [node for node in remaining if set(node["prerequisites"]) <= passed]
    implemented = [node["id"] for node in ready if node["status"] == "implemented" and node["id"] not in STARTER_NODES]
    opening_missing = sorted(STARTER_NODES - passed)
    return {
        "verified": [node["id"] for node in ordered if node["id"] in passed],
        "openingReceiptsMissing": opening_missing,
        "ready": implemented,
        "readyForImplementation": [node["id"] for node in ready if node["status"] == "planned"],
        "waitingFor": {
            node["id"]: [dep for dep in node["prerequisites"] if dep not in passed]
            for node in remaining if node not in ready
        },
        "paused": paused,
        "interruption": unresolved,
        "next": implemented[0] if implemented and not (unresolved or paused or opening_missing) else None,
        "complete": not remaining,
    }


class PlayerAreaBusy(McpError):
    """The player is too close to begin a scoped action."""


class FactoryRun:
    def __init__(self, journal_dir, *, unattended=False, actor_scoped=False):
        self.client = McpClient()
        self.directory = journal_dir
        self.state_file = self.directory / "game-receipts.json"
        self.log = read_json(self.state_file)
        self.player_pose = None
        self.unattended = unattended
        self.in_work_unit = False
        self.attempt = {}
        self.attempt_file = None
        self.world_id = self.guard()["worldId"]
        if unattended and not actor_scoped:
            self.player_pose = self.idle_pose()
            time.sleep(2)
            self.check_takeover()

    def guard(self):
        info = self.client.call("get_game_info")
        if info.get("sessionName") != SESSION or not info.get("hasPawn") or info.get("inMainMenu"):
            raise McpError(f"Load the playable {SESSION} session first: {info}")
        if not info.get("worldId") or info["worldId"] != getattr(self, "world_id", info["worldId"]):
            raise McpError(f"The world changed during the run: {info}")
        return info

    def idle_pose(self):
        state = self.client.call("get_player_state", timeout=8)
        if any(abs(speed) > 1 for speed in state["velocityCmPerSec"].values()):
            raise McpError("The player is moving")
        return state["positionMeters"], state["yawDegrees"]

    def check_takeover(self):
        if self.unattended and not getattr(self, "in_work_unit", False) and (STATE_DIR / "pause").exists():
            raise McpError("The campaign is paused by the local pause file")
        if self.player_pose is not None and self.idle_pose() != self.player_pose:
            raise McpError("The player moved or turned during the run")

    @contextmanager
    def work_unit(self, actors):
        """Admit a short group before any inventory moves, then finish its paired transfers."""
        self.guard()
        self.check_takeover()
        if player_near_actors(self, actors):
            raise PlayerAreaBusy("Yielding while the player is near a campaign work actor")
        self.in_work_unit = True
        try:
            yield
        finally:
            self.in_work_unit = False

    def mutate(self, tool, args):
        if tool not in MUTATIONS:
            raise McpError(f"This operation is outside the Factory First build loop: {tool}")
        self.guard()
        self.check_takeover()
        entry = None
        if self.attempt_file is not None and self.attempt:
            # A held attempt lists every requested change so recovery can be planned from it.
            entry = {"tool": tool, "args": args}
            self.attempt.setdefault("mutations", []).append(entry)
            write_json(self.attempt_file, self.attempt)
        result = self.client.call(tool, args)
        if entry is not None:
            # The native reply is kept too, so a stopped attempt can be reconciled from it.
            entry["result"] = result
            write_json(self.attempt_file, self.attempt)
        return result

    def phase_one_open(self):
        self.guard()
        phase = self.client.call("get_progression")["phase"]
        if phase["currentIndex"] != 0 or phase["targetIndex"] != 1:
            raise McpError("External Biomass is limited to the opening supply and the period before Phase 1 launches")

    def supply_item(self, item, count, storage=None):
        if self.unattended:
            raise McpError("External inventory grants require a manual run")
        self.phase_one_open()
        args = {"item": item, "count": count}
        if storage:
            args.update({f"storage_{axis}": value for axis, value in storage["at"].items()})
        result = self.client.call("give_item", args)
        if result["added"] != count or (storage and result["target"] != storage["built"]):
            raise McpError(f"Could not place the full starter grant: {result}")

    def place(self, name, x, y, z=None, **options):
        if z is None:
            z = ground_z(self.client, x, y) + 0.3
        built = self.mutate("build", {"query": name, **point(x, y, z), **options})
        if "built" not in built:
            raise McpError(f"The game did not build {name}: {built}")
        return built

    def save(self, checkpoint):
        result = self.mutate("save_game", {"name": checkpoint})
        if not result["ok"] or result["sessionName"] != SESSION:
            raise McpError(f"Could not save {checkpoint}: {result}")
        return checkpoint

    def viewport(self, name):
        self.guard()
        self.check_takeover()
        data, images, is_error = self.client.call_raw("screenshot", {
            "format": "jpeg", "quality": 84, "max_width": 1280,
        })
        if is_error or not images or data.get("source") != "viewport":
            raise McpError(f"The live viewport screenshot was unavailable: {data}")
        relative = pathlib.Path("screenshots") / f"{name}.jpg"
        (self.directory / relative).write_bytes(base64.b64decode(images[0]["data"]))
        return relative.as_posix()

    def record(self, node, result):
        self.log[node] = {
            "recordedAt": datetime.now(ZoneInfo("America/Denver")).isoformat(timespec="seconds"),
            "session": SESSION,
            "worldId": self.world_id,
            **result,
        }
        if result.get("screenshot") and result.get("save"):
            photos = [result["screenshot"], *result.get("additionalScreenshots", [])]
            with (self.directory / "journal.md").open("a", encoding="utf-8") as journal:
                stamp = self.log[node]["recordedAt"]
                title = node.replace("_", " ").capitalize()
                journal.write(
                    f"\n## {title} · {stamp}\n\n{result['summary']}. "
                    f"Saved as `{result['save']}`.\n"
                )
                for photo in photos:
                    journal.write(f"\n![Live game viewport]({photo})\n")
        write_json(self.state_file, self.log)
        print(f"{node} PASS  {result.get('summary', '')}", flush=True)

    def record_attempt(self, node, error):
        stamp = datetime.now(ZoneInfo("America/Denver"))
        image_name = f"attempt-{stamp:%Y%m%d-%H%M%S}-{node}"
        try:
            viewport = self.viewport(image_name)
        except (McpError, OSError):
            viewport = None
        with (self.directory / "journal.md").open("a", encoding="utf-8") as journal:
            journal.write(f"\n## {node.replace('_', ' ').capitalize()} paused · {stamp.isoformat(timespec='seconds')}\n\n")
            journal.write(f"The live check stopped with this result.\n\n```text\n{error}\n```\n")
            if viewport:
                journal.write(f"\n![Live viewport at the interruption]({viewport})\n")

    def stocktake(self):
        quarry = self.log["concrete_quarry"]
        copper = self.log["copper_pavilion"]
        buffers = {
            "Concrete": [quarry["buffer"]],
            "Wire": [copper["wireBuffer"]],
            "Cable": [copper["cableBuffer"]],
            FUEL: self.log["starter_supply"]["fuelContainers"],
        }
        stored = {}
        for item, containers in buffers.items():
            stored[item] = sum(storage_count(self, store, item) for store in containers)
        if min(stored["Concrete"], stored["Cable"], stored[FUEL]) <= 0:
            raise McpError(f"The opening factories or starter fuel need attention: {stored}")
        inventory = inv_counts(self.client)
        return {
            "summary": (
                f"Counted {stored['Concrete']} machine-made Concrete, {stored['Cable']} Cable, "
                f"{stored['Wire']} buffered Wire and {stored[FUEL]} reserve Biomass. "
                f"The player holds {inventory.get('Wire', 0)} Wire for the Iron Viaduct"
            ),
            "stored": stored,
            "inventory": inventory,
            "save": self.save("factory_first_stocktake"),
            "screenshot": self.viewport("13-opening-stocktake"),
        }

    def landing(self):
        self.guard()
        saves = self.client.call("list_saves", {"session": SESSION, "limit": 100})["saves"]
        if not any(row["saveName"] == CLEAN and row["sessionName"] == SESSION for row in saves):
            raise McpError(f"The clean baseline {CLEAN} is missing")
        self.phase_one_open()
        return {"summary": "Clean Grass Fields checkpoint verified", "save": CLEAN,
                "startingInventory": inv_counts(self.client)}

    def site_survey(self):
        position = self.client.call("get_player_state")["positionMeters"]
        nodes = {}
        for item in ("Iron Ore", "Copper Ore", "Limestone", "Coal"):
            result = self.client.call("get_resource_nodes", {"resource": item, "limit": 2000})
            ranked = sorted(
                (row for row in result["nodes"] if not row["isDeposit"]),
                key=lambda row: math.hypot(row["x"] - position["x"], row["y"] - position["y"]),
            )
            if not ranked:
                raise McpError(f"No {item} nodes were visible to the survey")
            nodes[item] = ranked[:4]
        return {"summary": "Located iron, copper, limestone and coal", "position": position, "resources": nodes}

    def starter_supply(self):
        self.phase_one_open()
        starting = self.log["landing"]["startingInventory"]
        if inv_counts(self.client) != starting:
            raise McpError("Inventory differs from the clean checkpoint. Restore the clean save before retrying the initial grant.")
        existing = self.client.call("list_buildables", {"limit": 1})["totalBuildables"]
        if existing:
            raise McpError(f"The opening supply must start with no existing buildables: {existing}")
        additions = {item: max(0, amount - starting.get(item, 0)) for item, amount in KIT.items()}
        for item, count in additions.items():
            if count:
                self.supply_item(item, count)
        after = inv_counts(self.client)
        if any(after.get(item, 0) < count for item, count in KIT.items()):
            raise McpError(f"The target starter inventory is incomplete: {after}")
        supply = []
        for x, y in CACHE_SITES:
            cache = self.place("Storage Container", x, y)
            self.supply_item(FUEL, FUEL_PER_CONTAINER, cache)
            supply.append(cache)

        for cache in supply:
            args = {f"near_{axis}": value for axis, value in cache["at"].items()}
            rows = self.client.call("list_storages", {**args, "radius_m": 2, "include_empty": True})["storages"]
            stored = sum(inventory_item_count(row["items"], FUEL) for row in rows)
            if stored != FUEL_PER_CONTAINER:
                raise McpError(f"Unexpected Biomass count at {cache['at']}: {stored}")
        checkpoint = self.save("factory_first_supplied")
        return {
            "summary": "Starter inventory and two containers with 5,000 Biomass verified",
            "save": checkpoint, "starterAdditions": additions, "biomass": 2 * FUEL_PER_CONTAINER,
            "fuelContainers": supply, "screenshot": self.viewport("02-starter-supply"),
        }

    def hub_and_logistics(self):
        previous = self.client.call("get_progression")["hub"]
        hub = {"built": "The HUB", "at": previous["location"]} if previous["tradingPostBuilt"] else self.place("The HUB", *HUB)
        for target in ("Schematic_1-1_C", "Schematic_1-2_C"):
            catalog = self.client.call("list_schematics", {"type": "milestone", "query": target})["schematics"]
            milestone = next(row for row in catalog if row["class"] == target)
            if milestone["purchased"]:
                continue
            deadline = time.monotonic() + 285
            while not self.client.call("get_progression")["hub"]["isShipAtTradingPost"]:
                if time.monotonic() >= deadline:
                    raise McpError("The HUB freighter did not return in time")
                time.sleep(4)
            selected = self.mutate("select_milestone", {"schematic": target})
            if not selected["isActive"]:
                raise McpError(f"The HUB did not select {target}: {selected}")
            paid = self.mutate("submit_milestone", {"schematic": target, "from_player_inventory": True, "launch": True})
            if not paid["purchased"] or not paid["launched"]:
                raise McpError(f"The freighter did not complete {target}: {paid}")
        return {"summary": "Built the HUB and paid for Base Building and Logistics", "hub": hub,
                "save": self.save("factory_first_logistics"), "screenshot": self.viewport("03-hub-and-logistics")}

    def add_biomass(self, count):
        self.phase_one_open()
        if not self.log.get("starter_supply") or not 1 <= count <= 10000:
            raise McpError("An initial supply receipt and a Biomass count from 1 to 10,000 are required")
        remaining = count
        receipts = []
        for cache in self.log["starter_supply"]["fuelContainers"]:
            args = {f"near_{axis}": value for axis, value in cache["at"].items()}
            rows = self.client.call("list_storages", {**args, "radius_m": 2, "include_empty": True})["storages"]
            if len(rows) != 1:
                raise McpError(f"The original Biomass container moved or was replaced: {args}")
            current = inventory_item_count(rows[0]["items"], FUEL)
            movable = min(remaining, max(0, FUEL_PER_CONTAINER - current))
            if movable:
                self.supply_item(FUEL, movable, cache)
                receipts.append({"storage": cache["at"], "added": movable})
                remaining -= movable
        if not receipts:
            raise McpError("The recorded fuel containers have no reserved capacity")
        name = datetime.now(ZoneInfo("America/Denver")).strftime("factory_first_biomass_%Y%m%d_%H%M%S_%f")
        self.record(name, {"summary": f"Added {count - remaining} Biomass", "transfers": receipts, "save": self.save(name)})
        if remaining:
            print(f"{remaining} Biomass stayed outside the world because the reserved containers reached their limit")

    def concrete_quarry(self):
        return build_concrete_quarry(self)


    def copper_pavilion(self):
        return build_copper_pavilion(self)

    def iron_viaduct_plates(self):
        return build_iron_viaduct_plates(self)

    def iron_viaduct_rods(self):
        return build_iron_viaduct_rods(self)

    def iron_viaduct(self):
        return build_iron_viaduct_screws(self)

    def stockpile_viaduct_rods(self):
        screw = self.log["iron_viaduct"]["constructor"]
        rods = self.log["iron_viaduct_rods"]
        screws, paused, needs_power = rod_stockpile_preflight(self)
        before = storage_count(self, rods["buffer"], "Iron Rod")
        if not paused:
            result = self.mutate("configure_machine", {**screw["at"], "radius_m": 1, "standby": True})
            if result.get("standby") is not True:
                raise McpError(f"The Screw Constructor did not enter standby: {result}")
        if needs_power:
            stock_burner(self, rods["burner"], ROD_STOCKPILE_FUEL)
            fuse = self.mutate("reset_power_fuse", {**pole_anchor(rods["pole"]), "radius_m": 5})
            if fuse["isTripped"]:
                raise McpError(f"The east Viaduct circuit is still tripped: {fuse}")
        after = wait_for_storage(self, rods["buffer"], "Iron Rod", before + 2, 60)
        if not machine_status_at(self.client, screw["at"], screw["built"])["isPaused"]:
            raise McpError("The Screw Constructor did not stay in standby")
        return {
            "summary": f"Reserved {screws} native Screws and retained {after - before} fresh Iron Rods",
            "screwsReserved": screws, "rodBufferBefore": before, "rodBufferAfter": after,
            "screwStandbySet": not paused,
            "biomassTransferred": ROD_STOCKPILE_FUEL if needs_power else 0,
            "screenshot": self.viewport("viaduct_rod_stockpile"),
            "save": self.save("factory_first_viaduct_rod_stockpile"),
        }

    def part_assembly(self):
        costs, withdrawals = part_assembly_plan(self)
        actual = {}
        for actor, item, count, slot in withdrawals:
            withdraw(self, actor, item, count, slot)
            source = "screwConstructorInput" if slot == "input" else "storage"
            actual.setdefault(source, {})[item] = count

        before = inv_counts(self.client)
        if any(before.get(item, 0) < count for item, count in costs.items()):
            raise McpError("The player's inventory changed before Part Assembly payment")
        selected = self.mutate("select_milestone", {"schematic": PART_ASSEMBLY})
        if not selected.get("isActive"):
            raise McpError(f"The HUB did not select Part Assembly: {selected}")
        paid = self.mutate("submit_milestone", {
            "schematic": PART_ASSEMBLY, "from_player_inventory": True, "launch": True,
        })
        # LaunchShip clears the native paid-off record, so a purchased schematic reports its
        # full cost as remainingCost. Purchase, refunds and exact debits are the evidence.
        if (not all(paid.get(key) is True for key in ("fromPlayerInventory", "isPaidOff", "purchased", "launched"))
                or paid.get("class") != PART_ASSEMBLY or paid.get("refundedItems") != 0
                or paid.get("shipAtTradingPost") is not False):
            raise McpError(f"The HUB did not complete Part Assembly: {paid}")
        after = inv_counts(self.client)
        if any(before[item] - after.get(item, 0) != count for item, count in costs.items()):
            raise McpError("Part Assembly inventory debits did not match the native milestone cost")
        if not part_assembly_schematic(self)["purchased"]:
            raise McpError("Part Assembly purchase was absent from the native schematic catalog")
        return {
            "summary": "Paid for Part Assembly with native factory materials and launched the HUB freighter",
            "costs": costs, "withdrawals": actual, "schematic": PART_ASSEMBLY,
            "freighterReturnSeconds": paid["timeUntilShipReturn"],
            "screenshot": self.viewport("part_assembly"),
            "save": self.save("factory_first_part_assembly"),
        }

    def restart_plate_production(self):
        plates = self.log["iron_viaduct_plates"]
        return restart_production(
            self, "plates_restart", plates["burner"], pole_anchor(plates["pole"]),
            plates["constructor"], "Recipe_IronPlate_C", plates["buffer"], "Iron Plate", 80,
        )

    def restart_cable_production(self):
        return restart_production(
            self, "cable_restart", PAVILION_BURNER, PAVILION_FUSE, PAVILION_CABLER,
            "Recipe_Cable_C", self.log["copper_pavilion"]["cableBuffer"], "Cable", 40,
        )


    def start_courtyard_wire(self):
        buffer, cache, before, reserve, fuel = courtyard_wire_preflight(self)
        pause_pavilion_cable(self)
        if fuel:
            fuel_pavilion_wire(self)
        paused = machine_status_at(self.client, PAVILION_CABLER["at"], PAVILION_CABLER["built"])
        coiler = machine_status_at(self.client, PAVILION_COILER["at"], PAVILION_COILER["built"])
        remaining = storage_count(self, cache, FUEL)
        if not paused["isPaused"] or reserve - remaining != fuel or (before < COURTYARD_WIRE and not coiler["hasPower"]):
            raise McpError("Could not verify the Pavilion standby, Wire power and reserve Biomass debit")
        return {
            "summary": "Reserved the Pavilion's Wire output for the first Courtyard wing",
            "wireBefore": before,
            "wireAfter": storage_count(self, buffer, "Wire"),
            "wireTarget": COURTYARD_WIRE,
            "biomassTransferred": fuel,
            "reserveBefore": reserve,
            "reserveAfter": remaining,
            "screenshot": self.viewport("courtyard_wire_start"),
            "save": self.save("factory_first_courtyard_wire_start"),
        }



def connect_belt(run, source, destination, *, inlet=None):
    start_status = machine_status_at(run.client, source["at"], source["built"])
    end_status = machine_status_at(run.client, destination["at"], destination["built"])
    start = next(port for port in start_status["connections"] if port["dir"] == "out")
    end = inlet if inlet is not None else next(port for port in end_status["connections"] if port["dir"] == "in")
    belt = run.mutate("build_belt", {
        **{f"from_{axis}": start[f"c{axis}"] for axis in ("x", "y", "z")},
        **{f"to_{axis}": end[f"c{axis}"] for axis in ("x", "y", "z")},
        "radius_m": 1, "query": "Conveyor Belt Mk.1",
    })
    if belt["from"]["class"] != source["built"] or belt["to"]["class"] != destination["built"]:
        raise McpError(f"The belt did not connect the intended machines: {belt}")


def pole_anchor(pole):
    return {**pole["at"], "z": pole["at"]["z"] + 5}


def connect_power(run, pole, machines):
    anchor = pole_anchor(pole)
    for machine in machines:
        socket = machine_status_at(run.client, machine["at"], machine["built"])["powerSockets"][0]
        wire = run.mutate("wire", {
            **{f"{axis}1": value for axis, value in anchor.items()},
            **{f"{axis}2": socket[f"p{axis}"] for axis in ("x", "y", "z")}, "r1": 5, "r2": 1,
            "charge_from": "player",
        })
        if not wire["sameCircuit"] or wire["b"]["class"] != machine["built"] or wire.get("chargedFrom") != "player":
            raise McpError(f"The wire did not connect the intended machine: {wire}")


def stock_burner(run, burner, count=40):
    cache = run.log["starter_supply"]["fuelContainers"][0]
    take = run.mutate("transfer_machine_item", {
        **cache["at"], "slot": "storage", "item": FUEL, "count": count, "to_machine": False,
    })
    if take["moved"] != count:
        raise McpError(f"The starter cache could not supply the planned fuel: {take}")
    fuel = run.mutate("transfer_machine_item", {
        **burner["at"], "slot": "fuel", "item": FUEL, "count": count,
    })
    if fuel["moved"] != count:
        raise McpError(f"Could not transfer the starter Biomass from player inventory to the burner: {fuel}")


def courtyard_supply_plan(run, *, repeat=False):
    west = run.log["iron_viaduct_plates"]
    east = run.log["iron_viaduct_rods"]
    screw = run.log["iron_viaduct"]
    courtyard = run.log["courtyard_reinforced_plates"]
    quarry_buffer = run.log["concrete_quarry"]["buffer"]
    quarry_at = quarry_buffer["at"]
    burner_class = PAVILION_BURNER["built"]
    constructor_class = PAVILION_CABLER["built"]
    quarry_burner = {"at": point(quarry_at["x"] - 7, quarry_at["y"] - 3, quarry_at["z"]),
                     "built": burner_class}
    quarry_constructor = {"at": point(quarry_at["x"], quarry_at["y"] - 17, quarry_at["z"] + 2),
                          "built": constructor_class}
    quarry_fuse = point(quarry_at["x"] - 7, quarry_at["y"] - 21, quarry_at["z"] + 7)
    pavilion = run.log["copper_pavilion"]
    circuits = [
        ("Screws", east["burner"], pole_anchor(east["pole"]), screw["constructor"], screw["buffer"], "Recipe_Screw_C"),
        ("Iron Plate", west["burner"], pole_anchor(west["pole"]), west["constructor"], west["buffer"], "Recipe_IronPlate_C"),
        ("Cable", PAVILION_BURNER, PAVILION_FUSE, PAVILION_CABLER, pavilion["cableBuffer"], "Recipe_Cable_C"),
        ("Concrete", quarry_burner, quarry_fuse, quarry_constructor, quarry_buffer, "Recipe_Concrete_C"),
        ("Reinforced Iron Plate", courtyard["burner"], pole_anchor(courtyard["pole"]),
         courtyard["assembler"], courtyard["buffer"], COURTYARD_RECIPE),
    ]
    caches = run.log["starter_supply"]["fuelContainers"]
    reserves = [storage_count(run, cache, FUEL) for cache in caches]
    if not any(reserves):
        raise McpError("Neither starter reserve has Biomass")
    player = run.client.call("get_player_state")["positionMeters"]
    statuses = {}
    clear_circuits = []
    for item, burner, fuse, machine, buffer, recipe in circuits:
        actors = supply_circuit_actors(burner, fuse, machine, buffer, caches)
        if any(player_near_actor(player, actor) for actor in actors):
            if repeat:
                continue
            raise McpError(f"Yielding while the player is near the {item} circuit or starter reserve")
        machine_status_at(run.client, burner["at"], burner_class)
        status = machine_status_at(run.client, machine["at"], machine["built"])
        valid_recipes = (recipe, "Recipe_Rotor_C") if repeat and item == "Reinforced Iron Plate" else (recipe,)
        if status["recipe"] not in valid_recipes:
            raise McpError(f"The recorded {item} machine changed recipe")
        own_standby = item == "Screws" and run.log["stockpile_viaduct_rods"]["screwStandbySet"]
        if status["isPaused"] and (repeat or not own_standby):
            if repeat:
                continue
            raise McpError(f"Yielding while the {item} machine is on standby without a campaign record")
        statuses[item] = status
        clear_circuits.append((item, burner, fuse, machine, buffer, recipe))
    if not clear_circuits:
        raise McpError("Yielding while all commissioned circuits or starter reserves are in use")
    return clear_circuits, caches, reserves, statuses


def supply_circuit_actors(burner, fuse, machine, buffer, caches):
    return burner["at"], fuse, machine["at"], buffer["at"], *(cache["at"] for cache in caches)


def refill_campaign_burner(run, burner, cache, available):
    count = min(available, 200)  # One native Biomass stack. The fuel slot accepts only what fits.
    if not count:
        return 0
    taken = withdraw(run, cache, FUEL, count)
    transfer = run.mutate("transfer_machine_item", {
        **burner["at"], "radius_m": 1, "slot": "fuel", "item": FUEL, "count": count,
    })
    moved = transfer["moved"]
    if transfer["machine"] != burner["built"] or not 0 <= moved <= count:
        raise McpError(f"Unexpected burner transfer: {transfer}")
    if transfer["playerCount"] != taken["playerCount"] - moved:
        raise McpError("The player's Biomass changed during the burner transfer")
    if moved < count:
        returned = run.mutate("transfer_machine_item", {
            **cache["at"], "radius_m": 1, "slot": "storage", "item": FUEL, "count": count - moved,
        })
        if (returned["machine"] != cache["built"] or returned["moved"] != count - moved
                or returned["playerCount"] != taken["playerCount"] - count):
            raise McpError(f"Could not return excess Biomass to its reserve: {returned}")
    return moved


def restore_courtyard_supply(run, plan, *, checkpoint="courtyard_supply_restored", repeat=False):
    circuits, caches, reserves, statuses = plan
    before = {item: storage_count(run, buffer, item) for item, _, _, _, buffer, _ in circuits}
    receipts = {}
    player_fuel = inv_counts(run.client).get(FUEL, 0) if repeat else None
    for item, burner, fuse, machine, buffer, _ in circuits:
        actors = supply_circuit_actors(burner, fuse, machine, buffer, caches)
        try:
            with (run.work_unit(actors) if repeat else nullcontext()):
                receipts[item] = refill_campaign_circuit(
                    run, burner, fuse, machine, caches, reserves, statuses[item],
                    before[item], repeat=repeat, restart_screws=item == "Screws",
                )
        except PlayerAreaBusy:
            if not repeat:
                raise

    if not receipts:
        raise PlayerAreaBusy("Yielding while the player is near all eligible circuits or starter reserves")

    if not repeat:
        wait_for_storage(run, circuits[0][4], "Screws", before["Screws"] + 4, 60)
    elif inv_counts(run.client).get(FUEL, 0) != player_fuel:
        raise McpError("The player Biomass count changed during the reserve refill")
    for item, _, _, machine, buffer, _ in circuits:
        if item not in receipts:
            continue
        status = machine_status_at(run.client, machine["at"], machine["built"])
        after = storage_count(run, buffer, item)
        receipts[item].update(hasPower=status["hasPower"], producing=status["isProducing"], bufferAfter=after)
        if not status["hasPower"] or status["isPaused"]:
            raise McpError(f"The restored {item} machine is still unpowered or on standby: {status}")
    if [storage_count(run, cache, FUEL) for cache in caches] != reserves:
        raise McpError("Native reserve debits differ from the recorded burner transfers")
    return {
        "summary": ("Topped up clear production circuits from native reserves and verified machine power"
                    if repeat else "Refilled the five commissioned circuits and verified fresh Screws in native storage"),
        "circuits": receipts,
        "reserveAfter": reserves,
        "screenshot": run.viewport(checkpoint),
        "save": run.save(f"factory_first_{checkpoint}"),
    }


def refill_campaign_circuit(run, burner, fuse, machine, caches, reserves, status, before, *,
                            repeat, restart_screws):
    loaded = 0
    for index, cache in enumerate(caches):
        moved = refill_campaign_burner(run, burner, cache, min(200 - loaded, reserves[index]))
        reserves[index] -= moved
        loaded += moved
        if reserves[index] or loaded == 200:
            break
    if restart_screws and status["isPaused"]:
        reply = run.mutate("configure_machine", {**machine["at"], "radius_m": 1, "standby": False})
        if reply["standby"] or reply["machine"] != machine["built"]:
            raise McpError(f"The campaign Screw standby did not release: {reply}")
    breaker = None
    if not repeat or not status["hasPower"]:
        breaker = run.mutate("reset_power_fuse", {**fuse, "radius_m": 5})
    if breaker and breaker["isTripped"]:
        raise McpError(f"The circuit at {fuse} is still tripped: {breaker}")
    return {"biomassTransferred": loaded, "fuse": breaker, "bufferBefore": before}


def player_near_actor(player, actor):
    return math.hypot(player["x"] - actor["x"], player["y"] - actor["y"]) < 12


def player_near_actors(run, actors):
    player = run.client.call("get_player_state")["positionMeters"]
    return any(player_near_actor(player, actor) for actor in actors)


def courtyard_batch_plan(run, output, expected, target, feed):
    courtyard = run.log["courtyard_reinforced_plates"]
    hopper = courtyard["hopper"]
    buffer = courtyard["buffer"]
    machine = courtyard["assembler"]
    player = run.client.call("get_player_state")["positionMeters"]
    targets = (hopper, machine) if output == "Rotor" else (hopper,)
    if any(player_near_actor(player, target["at"]) for target in targets):
        raise McpError("Yielding while the player is near a Courtyard batch target")
    for item, count in expected.items():
        have = storage_count(run, buffer, item)
        if have != count:
            raise McpError(f"The Courtyard has {have} of {count} expected {item} in its output buffer")
    status = machine_status_at(run.client, machine["at"], machine["built"])
    if (status["recipe"] != COURTYARD_RECIPE or status["isPaused"] or not status["hasPower"]
            or status["isProducing"] or status["inputInventory"] or status["outputInventory"]):
        raise McpError(f"The Courtyard Assembler is not empty, powered and ready: {status}")
    sources = courtyard_buffers(run)
    for item, count in feed.items():
        if player_near_actor(player, sources[item]["at"]):
            raise McpError(f"Yielding while the player is near the {item} buffer")
        have = storage_count(run, sources[item], item)
        if have < count:
            raise McpError(f"The Viaduct has {have} of {count} {item} needed for the Courtyard batch")
    for item in set(feed) | set(COURTYARD_INPUTS):
        if storage_count(run, hopper, item):
            raise McpError(f"The Courtyard hopper already holds {item}")
    return courtyard, sources, feed, output, expected[output], target


def courtyard_plate_batch_plan(run):
    batch = COURTYARD_BATCHES["bootstrap_courtyard_plates"]
    return courtyard_batch_plan(run, batch["item"], batch["before"], batch["target"], batch["feed"])


def courtyard_rotor_batch_plan(run):
    batch = COURTYARD_BATCHES["bootstrap_courtyard_rotors"]
    return courtyard_batch_plan(run, batch["item"], batch["before"], batch["target"], batch["feed"])


def courtyard_batch_allowance(feed, recipe, crafts):
    """A conservative bound for one mixed Mk.1 belt to carry the whole feed, craft it and deliver it.

    One hopper feeds the Assembler over one belt, so the hopper may send every Screw before the first
    Plate (live: 84 Screws went ahead of the Plates and the first output missed a 90 s window). Then
    every craft can run after the conveying, so the bound counts them all.
    """
    conveying = sum(feed.values()) / BELT_ITEMS_PER_SECOND
    crafting = crafts * COURTYARD_CYCLE_SECONDS[recipe]
    return math.ceil(conveying + crafting + COURTYARD_BATCH_TRANSIT_SECONDS)


def storage_items(run, store):
    area = {f"near_{axis}": value for axis, value in store["at"].items()}
    rows = run.client.call("list_storages", {**area, "radius_m": 2, "include_empty": True})["storages"]
    if len(rows) != 1 or rows[0]["class"] != store["built"]:
        raise McpError(f"The recorded storage is unavailable at {store['at']}")
    return rows[0]["items"]


def verify_courtyard_batch(run, courtyard, feed, item, target, recipe, timeout):
    """Wait, reading only, until the batch is drained into its output buffer at exactly the target."""
    hopper, buffer, machine = courtyard["hopper"], courtyard["buffer"], courtyard["assembler"]
    deadline = time.monotonic() + timeout
    while True:
        run.guard()
        have = storage_count(run, buffer, item)
        if have > target:
            raise McpError(f"The Courtyard output holds {have} {item}, more than the batch target {target}")
        status = machine_status_at(run.client, machine["at"], machine["built"])
        if status["recipe"] != recipe:
            raise McpError(f"The Courtyard Assembler changed recipe during the batch: {status}")
        left = storage_items(run, hopper)
        drained = (not left and not status["isProducing"]
                   and not status["inputInventory"] and not status["outputInventory"])
        if have == target and drained:
            return have
        if time.monotonic() >= deadline:
            raise McpError(
                f"The Courtyard batch did not drain to {target} {item} within {timeout} s: output {have}, "
                f"hopper {left}, producing {status['isProducing']}, input {status['inputInventory']}, "
                f"output slot {status['outputInventory']}"
            )
        time.sleep(2)


def load_courtyard_batch(run, plan, checkpoint, recipe=None):
    courtyard, sources, feed, item, before, target = plan
    hopper, machine = courtyard["hopper"], courtyard["assembler"]
    actors = [hopper["at"], *(sources[ingredient]["at"] for ingredient in feed)]
    if recipe:
        actors.append(machine["at"])
    with run.work_unit(actors):
        if recipe:
            reply = run.mutate("set_recipe", {**machine["at"], "radius_m": 1, "recipe": recipe})
            status = machine_status_at(run.client, machine["at"], machine["built"])
            if not reply["recipeSet"] or status["recipe"] != recipe:
                raise McpError(f"The Courtyard did not select {recipe}: {reply}, {status}")
        for ingredient, count in feed.items():
            taken = withdraw(run, sources[ingredient], ingredient, count)
            reply = run.mutate("transfer_machine_item", {
                **hopper["at"], "radius_m": 1, "slot": "storage", "item": ingredient, "count": count,
            })
            if (reply["machine"] != hopper["built"] or reply["moved"] != count
                    or reply["playerCount"] != taken["playerCount"] - count):
                raise McpError(f"The Courtyard hopper did not accept {count} {ingredient}: {reply}")
    recipe = recipe or COURTYARD_RECIPE
    allowance = courtyard_batch_allowance(feed, recipe, target - before)
    output = verify_courtyard_batch(run, courtyard, feed, item, target, recipe, allowance)
    return {
        "summary": f"Loaded native Viaduct materials and verified the drained batch at {target} {item} in native storage",
        "inputs": feed, "bufferBefore": before, "bufferAfter": output, "target": target,
        "allowanceSeconds": allowance,
        "screenshot": run.viewport(checkpoint),
        "save": run.save(f"factory_first_{checkpoint}"),
    }


def bootstrap_courtyard_plates(run, plan):
    return load_courtyard_batch(run, plan, COURTYARD_BATCHES["bootstrap_courtyard_plates"]["checkpoint"])


def bootstrap_courtyard_rotors(run, plan):
    batch = COURTYARD_BATCHES["bootstrap_courtyard_rotors"]
    return load_courtyard_batch(run, plan, batch["checkpoint"], recipe=batch["recipe"])


def wait_for_storage(run, store, item, minimum, timeout):
    deadline = time.monotonic() + timeout
    area = {f"near_{axis}": value for axis, value in store["at"].items()}
    while True:
        storage = run.client.call("list_storages", {**area, "radius_m": 2})["storages"]
        count = sum(inventory_item_count(box["items"], item) for box in storage)
        if count >= minimum:
            return count
        if time.monotonic() >= deadline:
            raise McpError(f"No verified delivery of {minimum} {item}: {storage}")
        time.sleep(2)


def storage_count(run, store, item):
    area = {f"near_{axis}": value for axis, value in store["at"].items()}
    rows = run.client.call("list_storages", {**area, "radius_m": 2, "include_empty": True})["storages"]
    if len(rows) != 1 or rows[0]["class"] != store["built"]:
        raise McpError(f"The recorded {item} buffer is unavailable at {store['at']}")
    return inventory_item_count(rows[0]["items"], item)



def build_concrete_quarry(run):
    limestone = run.log["site_survey"]["resources"]["Limestone"][0]
    miner = run.place(
        "Miner Mk.1", limestone["x"], limestone["y"], limestone["z"],
        allow_synthetic_node_placement=True,
    )
    miner_at = miner["at"]
    status = machine_status_at(run.client, miner_at, miner["built"])
    output = next(port for port in status["connections"] if port["dir"] == "out")
    dx = output["cx"] - miner_at["x"]
    dy = output["cy"] - miner_at["y"]
    length = math.hypot(dx, dy)
    if length < 1:
        raise McpError(f"The limestone miner's outlet direction is unclear: {output}")
    # Use the native outlet direction to lay out a compact loading apron beside the quarry.
    if abs(dx) > abs(dy):
        along_x, along_y = math.copysign(1, dx), 0
    else:
        along_x, along_y = 0, math.copysign(1, dy)
    side_x, side_y = -along_y, along_x

    def site(along, side):
        return (
            output["cx"] + along * along_x + side * side_x,
            output["cy"] + along * along_y + side * side_y,
        )

    upper_deck = [site(along, side) for along in (15, 23) for side in (0, 8)]
    loading_apron = [site(along, side) for along in (31, 39) for side in (0, 8)]
    upper_ground = max(ground_z(run.client, *cell) for cell in upper_deck)
    lower_ground = max(ground_z(run.client, *cell) for cell in loading_apron)
    apron = max(lower_ground + 1, upper_ground - 1)
    deck = apron + 2
    for cells, height in ((upper_deck, deck), (loading_apron, apron)):
        for x, y in cells:
            run.place("Foundation (1\u202fm)", x, y, height, flat_z=height, grid=8)
    yaw = math.degrees(math.atan2(along_y, along_x)) - 90
    quarry = run.place("Constructor", *site(17, 4), deck + 0.6, flat_z=deck + 0.51, yaw=yaw)
    store = run.place("Storage Container", *site(34, 4), apron + 0.6, flat_z=apron + 0.51, yaw=yaw)
    burner = run.place("Desc_GeneratorBiomass_Automated_C", *site(31, 11), apron + 0.6, flat_z=apron + 0.51)
    pole = run.place("Power Pole Mk.1", *site(13, 11), deck + 0.6)
    recipe = run.mutate("set_recipe", {**quarry["at"], "recipe": "Recipe_Concrete_C"})
    if recipe["recipe"] != "Recipe_Concrete_C":
        raise McpError(f"The quarry selected the wrong recipe: {recipe}")

    connect_belt(run, miner, quarry)
    connect_belt(run, quarry, store)
    connect_power(run, pole, (miner, quarry, burner))
    stock_burner(run, burner)
    run.mutate("reset_power_fuse", {**pole_anchor(pole), "radius_m": 5})
    concrete = wait_for_storage(run, store, "Concrete", 5, 160)
    return {"summary": f"Native quarry belt delivered {concrete} Concrete", "buffer": store,
            "save": run.save("factory_first_quarry"), "screenshot": run.viewport("04-quarry-first-output")}



def build_copper_pavilion(run):
    copper = run.log["site_survey"]["resources"]["Copper Ore"][0]
    if math.hypot(copper["x"] + 333, copper["y"] - 2316) > 5:
        raise McpError(f"The Copper Pavilion layout needs its surveyed ridge: {copper}")
    miner = run.place(
        "Miner Mk.1", copper["x"], copper["y"], copper["z"], allow_synthetic_node_placement=True,
    )
    # Two long wings and one crossing at the back leave most of the center open.
    plane = -17.5
    wings = [(x, y) for x in (-332, -308) for y in range(2340, 2381, 8)]
    gallery = [(x, y) for x in (-324, -316) for y in (2372, 2380)]
    utility = [(-324, 2340), (-316, 2340), (-316, 2348)]
    for x, y in wings + gallery + utility:
        run.place("Foundation (1\u202fm)", x, y, plane, flat_z=plane, grid=8)

    def deck(name, x, y, yaw=0):
        return run.place(name, x, y, plane + 0.6, flat_z=plane + 0.51, yaw=yaw)

    smelter = deck("Smelter", -332, 2344)
    coiler = deck("Constructor", -332, 2358)
    wire_buffer = deck("Storage Container", -332, 2371)
    cabler = deck("Constructor", -308, 2372, yaw=180)
    cable_buffer = deck("Storage Container", -308, 2355, yaw=180)
    burner = deck("Desc_GeneratorBiomass_Automated_C", -316, 2340)
    pole_a = deck("Power Pole Mk.1", -325, 2342)
    pole_b = deck("Power Pole Mk.1", -308, 2380)
    for actor, recipe in ((smelter, "Recipe_IngotCopper_C"), (coiler, "Recipe_Wire_C"), (cabler, "Recipe_Cable_C")):
        selected = run.mutate("set_recipe", {**actor["at"], "recipe": recipe})
        if selected["recipe"] != recipe:
            raise McpError(f"The pavilion machine did not select {recipe}: {selected}")

    left, right = pole_anchor(pole_a), pole_anchor(pole_b)
    joined = run.mutate("wire", {
        **{f"{axis}1": value for axis, value in left.items()},
        **{f"{axis}2": value for axis, value in right.items()}, "r1": 5, "r2": 5,
        "charge_from": "player",
    })
    if not joined["sameCircuit"] or joined.get("chargedFrom") != "player":
        raise McpError(f"The pavilion power poles did not join: {joined}")
    connect_power(run, pole_a, (burner, miner, smelter))
    connect_power(run, pole_b, (coiler, cabler))
    for a, b in ((miner, smelter), (smelter, coiler), (coiler, wire_buffer), (cabler, cable_buffer)):
        connect_belt(run, a, b)
    stock_burner(run, burner)
    run.mutate("reset_power_fuse", {**left, "radius_m": 5})

    # Fill part of the Wire buffer before opening the Cable wing to prove both outputs.
    wire = wait_for_storage(run, wire_buffer, "Wire", 10, 170)
    connect_belt(run, wire_buffer, cabler)
    cable = wait_for_storage(run, cable_buffer, "Cable", 5, 165)
    return {
        "summary": f"U-shaped pavilion delivered {wire} Wire and {cable} Cable into its two buffers",
        "wireBuffer": wire_buffer, "cableBuffer": cable_buffer,
        "save": run.save("factory_first_copper"), "screenshot": run.viewport("08-copper-first-output"),
    }



def withdraw(run, actor, item, count, slot="storage"):
    result = run.mutate("transfer_machine_item", {
        **actor["at"], "radius_m": 1, "slot": slot, "item": item,
        "count": count, "to_machine": False,
    })
    if result["moved"] != count or result["machine"] != actor["built"]:
        raise McpError(f"Could not withdraw {count} {item}: {result}")
    return result


PAVILION_CABLER = {"at": point(-308, 2372, -17), "built": "Build_ConstructorMk1_C"}
PAVILION_BURNER = {"at": point(-316, 2340, -17), "built": "Build_GeneratorBiomass_Automated_C"}
PAVILION_FUSE = point(-325, 2342, -12)
PAVILION_COILER = {"at": point(-332, 2358, -17), "built": "Build_ConstructorMk1_C"}
PAVILION_BOOTSTRAP_FUEL = 12
COURTYARD_WIRE = 28
WIRE_BOOTSTRAP_TIMEOUT = 150


def restart_production(run, checkpoint, burner, fuse_point, constructor, recipe, buffer, item, fuel):
    status = machine_status_at(run.client, constructor["at"], constructor["built"])
    if status["recipe"] != recipe or status["isPaused"] or not all(
        connection["connected"] for connection in status["connections"]
    ):
        raise McpError(f"The recorded {item} line is not ready to run: {status}")
    machine_status_at(run.client, burner["at"], burner["built"])
    cache = run.log["starter_supply"]["fuelContainers"][0]
    before = storage_count(run, buffer, item)
    reserve = storage_count(run, cache, FUEL)
    if not status["hasPower"]:
        if reserve < fuel:
            raise McpError(f"The starter cache has {reserve} of {fuel} required Biomass")
        stock_burner(run, burner, fuel)
        fuse = run.mutate("reset_power_fuse", {**fuse_point, "radius_m": 5})
        if fuse["isTripped"]:
            raise McpError(f"The {item} circuit is still tripped: {fuse}")
    else:
        fuel = 0
    after = wait_for_storage(run, buffer, item, before + 2, 90)
    status = machine_status_at(run.client, constructor["at"], constructor["built"])
    remaining = storage_count(run, cache, FUEL)
    if not status["hasPower"] or reserve - remaining != fuel:
        raise McpError(f"The {item} restart did not verify power and the expected Biomass debit")
    return {
        "summary": f"The powered {item} line delivered {after - before} fresh {item} to its native buffer",
        "bufferBefore": before, "bufferAfter": after, "biomassTransferred": fuel,
        "reserveBefore": reserve, "reserveAfter": remaining,
        "screenshot": run.viewport(checkpoint),
        "save": run.save(f"factory_first_{checkpoint}"),
    }


def pavilion_standby_marker():
    return STATE_DIR / "pavilion-standby.json"


def set_pavilion_standby(run, standby):
    result = run.mutate("configure_machine", {**PAVILION_CABLER["at"], "radius_m": 1, "standby": standby})
    if result["standby"] != standby:
        action = "put the Pavilion's Cable Constructor on standby" if standby else "restart the Pavilion's Cable Constructor"
        raise McpError(f"Could not {action}: {result}")


def pause_pavilion_cable(run):
    marker = pavilion_standby_marker()
    STATE_DIR.mkdir(parents=True, exist_ok=True)
    write_json(marker, {
        "attemptId": (getattr(run, "attempt", None) or {}).get("id"),
        "setAt": datetime.now(ZoneInfo("America/Denver")).isoformat(timespec="seconds"),
        "machine": PAVILION_CABLER,
    })
    set_pavilion_standby(run, True)


def fuel_pavilion_wire(run):
    stock_burner(run, PAVILION_BURNER, PAVILION_BOOTSTRAP_FUEL)
    fuse = run.mutate("reset_power_fuse", {**PAVILION_FUSE, "radius_m": 5})
    if fuse["isTripped"]:
        raise McpError(f"The Copper Pavilion did not restart: {fuse}")


def courtyard_wire_preflight(run):
    buffer = run.log["copper_pavilion"]["wireBuffer"]
    cache = run.log["starter_supply"]["fuelContainers"][0]
    cabler = machine_status_at(run.client, PAVILION_CABLER["at"], PAVILION_CABLER["built"])
    coiler = machine_status_at(run.client, PAVILION_COILER["at"], PAVILION_COILER["built"])
    if (cabler["recipe"] != "Recipe_Cable_C" or cabler["isPaused"] or pavilion_standby_marker().exists()
            or coiler["recipe"] != "Recipe_Wire_C" or coiler["isPaused"]
            or not all(port["connected"] for port in coiler["connections"])):
        raise McpError("The recorded Pavilion Wire and Cable path is unavailable")
    machine_status_at(run.client, PAVILION_BURNER["at"], PAVILION_BURNER["built"])
    before = storage_count(run, buffer, "Wire")
    reserve = storage_count(run, cache, FUEL)
    fuel = PAVILION_BOOTSTRAP_FUEL if before < COURTYARD_WIRE and not coiler["hasPower"] else 0
    if reserve < fuel:
        raise McpError(f"The starter cache has {reserve} of {fuel} required Biomass")
    return buffer, cache, before, reserve, fuel


COURTYARD_DECK = [(x, y) for x in (-572, -564, -556) for y in range(2372, 2405, 8)]
COURTYARD_FLOOR = -37.5
COURTYARD_SURFACE = COURTYARD_FLOOR + 0.51
COURTYARD_AREA = {"near_x": -564, "near_y": 2388, "near_z": COURTYARD_FLOOR, "radius_m": 26}
COURTYARD_RECIPE = "Recipe_IronPlateReinforced_C"
COURTYARD_INPUTS = {"Iron Plate": 6, "Screws": 12}
COURTYARD_FUEL = 40
# Live Mk.1 belt rate and native cycle times. The transit term covers the hopper-to-Assembler belt,
# the output belt and polling (live: the eighth plate of the first batch reached the buffer well
# after the Assembler had drained).
BELT_ITEMS_PER_SECOND = 1.0
COURTYARD_CYCLE_SECONDS = {COURTYARD_RECIPE: 12, "Recipe_Rotor_C": 15}
COURTYARD_BATCH_TRANSIT_SECONDS = 45
COURTYARD_RECONCILE_WAIT = 60
COURTYARD_BATCHES = {
    "bootstrap_courtyard_plates": {
        "recipe": COURTYARD_RECIPE, "item": "Reinforced Iron Plate", "target": 8,
        "before": {"Reinforced Iron Plate": 1}, "checkpoint": "courtyard_plate_batch",
        "feed": {item: count * 7 for item, count in COURTYARD_INPUTS.items()},
    },
    "bootstrap_courtyard_rotors": {
        "recipe": "Recipe_Rotor_C", "item": "Rotor", "target": 4, "setRecipe": True,
        "before": {"Reinforced Iron Plate": 8, "Rotor": 0}, "checkpoint": "courtyard_rotor_batch",
        "feed": {"Iron Rod": 20, "Screws": 100},
    },
}
COURTYARD_ASSEMBLER = (-562, 2387)
# Clearance was measured live with dry-run holograms beside the placed Assembler, whose inlets sit at
# y 2381 and outlet at y 2392. A Storage Container at x -564 or -568 is refused from y 2373.5 north
# (FGCDEncroachingClearance), and the output container is refused at y 2398 and south. Two hoppers
# cannot both sit in line with inlets 4 m apart, so one hopper in line with the west inlet carries
# the Plates and Screws on one straight belt; the Assembler takes either input from any inlet.
COURTYARD_HOPPER = (-564, 2372)
COURTYARD_OUTPUT = (-562, 2401)
COURTYARD_BURNER = (-572, 2398)
COURTYARD_POLE = (-573, 2386)
COURTYARD_PLACEMENTS = (
    ("Storage Container", COURTYARD_HOPPER), ("Storage Container", COURTYARD_OUTPUT),
    ("Desc_GeneratorBiomass_Automated_C", COURTYARD_BURNER), ("Power Pole Mk.1", COURTYARD_POLE),
)
# Two straight Mk.1 belts of about 6.5 m. The Viaduct's two belts of about 8.5 m took 10 Plates.
COURTYARD_BELT_PLATES = 10
# Native debits of the deck and Assembler. Each 1 m foundation takes 2 Iron Plates as well as the
# 5 Concrete that recipe readback lists (live: extraCostDeducted 7 per tile).
COURTYARD_SHELL_COST = {
    "Iron Plate": 2 * len(COURTYARD_DECK), "Concrete": 5 * len(COURTYARD_DECK),
    "Reinforced Iron Plate": 8, "Rotor": 4, "Cable": 10,
}
# Two Storage Containers (10 Plates, 10 Rods each), the Biomass Burner (15 Plates, 15 Rods, 25 Wire),
# the pole (3 Wire, 1 Rod, 1 Concrete), belts, two Power Lines and the first craft's inputs.
COURTYARD_FINISH_BUDGET = {
    "Iron Plate": 2 * 10 + 15 + COURTYARD_BELT_PLATES + COURTYARD_INPUTS["Iron Plate"],
    "Iron Rod": 2 * 10 + 15 + 1, "Wire": COURTYARD_WIRE, "Concrete": 1, "Cable": 2,
    "Screws": COURTYARD_INPUTS["Screws"],
}
COURTYARD_BUDGET = {
    item: COURTYARD_SHELL_COST.get(item, 0) + COURTYARD_FINISH_BUDGET.get(item, 0)
    for item in {**COURTYARD_SHELL_COST, **COURTYARD_FINISH_BUDGET}
}
# The budget attempt 7418f345 withdrew against: it left out the deck's Iron Plates.
COURTYARD_FIRST_ATTEMPT_BUDGET = {
    "Iron Plate": 70, "Iron Rod": 46, "Concrete": 76, "Cable": 12, "Wire": COURTYARD_WIRE, "Screws": 12,
    "Reinforced Iron Plate": 8, "Rotor": 4,
}


def courtyard_buffers(run):
    return {
        "Iron Plate": run.log["iron_viaduct_plates"]["buffer"],
        "Iron Rod": run.log["iron_viaduct_rods"]["buffer"],
        "Screws": run.log["iron_viaduct"]["buffer"],
        "Concrete": run.log["concrete_quarry"]["buffer"],
        "Wire": run.log["copper_pavilion"]["wireBuffer"],
        "Cable": run.log["copper_pavilion"]["cableBuffer"],
    }


def courtyard_player_clear(run):
    player = run.client.call("get_player_state")["positionMeters"]
    if -586 <= player["x"] <= -542 and 2358 <= player["y"] <= 2418:
        raise McpError("Yielding while the player is in the Courtyard work area")


def courtyard_withdrawals(run, buffers, held, budget):
    withdrawals = {}
    for item, required in budget.items():
        have = held.get(item, 0)
        if have < required:
            buffered = storage_count(run, buffers[item], item) if item in buffers else 0
            if have + buffered < required:
                raise McpError(f"The Courtyard has {have + buffered} of {required} required {item}")
            withdrawals[item] = required - have
    return withdrawals


def courtyard_fuel_reserve(run):
    cache = run.log["starter_supply"]["fuelContainers"][0]
    reserve = storage_count(run, cache, FUEL)
    if reserve < COURTYARD_FUEL:
        raise McpError(f"The Courtyard has {reserve} of {COURTYARD_FUEL} required reserve Biomass")
    return cache, reserve


def courtyard_plates_preflight(run):
    courtyard_player_clear(run)
    area = run.client.call("find_buildables", COURTYARD_AREA)
    if area["totalMatches"]:
        raise McpError(f"The surveyed Courtyard footprint is occupied: {area['items']}")
    for x, y in COURTYARD_DECK:
        for dx in (-4, 0, 4):
            for dy in (-4, 0, 4):
                if ground_z(run.client, x + dx, y + dy) > COURTYARD_FLOOR - 0.5:
                    raise McpError(f"Terrain rises into the Courtyard deck at {(x + dx, y + dy)}")
    marker = read_json(pavilion_standby_marker())
    startup = run.log["start_courtyard_wire"]
    cabler = machine_status_at(run.client, PAVILION_CABLER["at"], PAVILION_CABLER["built"])
    if (not startup.get("attemptId") or marker.get("attemptId") != startup["attemptId"]
            or marker.get("machine") != PAVILION_CABLER or not cabler["isPaused"]
            or cabler["recipe"] != "Recipe_Cable_C"):
        raise McpError("The Pavilion Cable standby no longer matches the campaign startup receipt")

    buffers = courtyard_buffers(run)
    before = inv_counts(run.client)
    withdrawals = courtyard_withdrawals(run, buffers, before, COURTYARD_BUDGET)
    cache, reserve = courtyard_fuel_reserve(run)
    return before, buffers, withdrawals, cache, reserve


def build_courtyard_plates(run, plan):
    before, buffers, withdrawals, cache, reserve = plan
    for item, count in withdrawals.items():
        withdraw(run, buffers[item], item, count)
    set_pavilion_standby(run, False)
    pavilion_standby_marker().unlink()

    start = inv_counts(run.client)
    for x, y in COURTYARD_DECK:
        run.place("Foundation (1\u202fm)", x, y, COURTYARD_FLOOR, flat_z=COURTYARD_FLOOR, grid=8)
    assembler = run.place("Assembler", *COURTYARD_ASSEMBLER, COURTYARD_SURFACE, flat_z=COURTYARD_SURFACE)
    after_shell = inv_counts(run.client)
    shell = {item: start.get(item, 0) - after_shell.get(item, 0) for item in COURTYARD_SHELL_COST}
    if shell != COURTYARD_SHELL_COST:
        raise McpError(f"The Courtyard deck and Assembler cost {shell}, not {COURTYARD_SHELL_COST}")
    outcome = finish_courtyard_plates(run, assembler, cache, reserve, after_shell)
    outcome["constructionCosts"] = courtyard_total_costs(shell, outcome["constructionCosts"])
    outcome["withdrawals"] = withdrawals
    return outcome


def courtyard_total_costs(shell, finish):
    return {item: shell.get(item, 0) + finish.get(item, 0) for item in {**shell, **finish}}


def courtyard_ports(status, assembler):
    """Return the Assembler's west inlet, east inlet and outlet, refusing an unexpected layout."""
    inlets = sorted((port for port in status["connections"] if port["dir"] == "in"), key=lambda port: port["cx"])
    outlets = [port for port in status["connections"] if port["dir"] == "out"]
    if (len(inlets) != 2 or len(outlets) != 1
            or any(port["cy"] >= assembler["at"]["y"] for port in inlets)
            or outlets[0]["cy"] <= assembler["at"]["y"]
            or abs(inlets[0]["cx"] - COURTYARD_HOPPER[0]) > 0.5
            or abs(outlets[0]["cx"] - COURTYARD_OUTPUT[0]) > 0.5):
        raise McpError(f"The Courtyard Assembler's belt ports are not where the hopper and output line up: {status}")
    return inlets[0], inlets[1], outlets[0]


def finish_courtyard_plates(run, assembler, cache, reserve, before):
    """Place the hopper, output, burner and pole beside a placed Assembler, then make the first plate."""
    surface = COURTYARD_SURFACE
    hopper = run.place("Storage Container", *COURTYARD_HOPPER, surface, flat_z=surface)
    output = run.place("Storage Container", *COURTYARD_OUTPUT, surface, flat_z=surface)
    burner = run.place("Desc_GeneratorBiomass_Automated_C", *COURTYARD_BURNER, surface, flat_z=surface)
    pole = run.place("Power Pole Mk.1", *COURTYARD_POLE, surface, flat_z=surface)
    run.mutate("set_recipe", {**assembler["at"], "radius_m": 1, "recipe": COURTYARD_RECIPE})
    status = machine_status_at(run.client, assembler["at"], assembler["built"])
    west, _, _ = courtyard_ports(status, assembler)
    if status["recipe"] != COURTYARD_RECIPE or any(port["connected"] for port in status["connections"]):
        raise McpError(f"The Courtyard Assembler did not take its recipe with free ports: {status}")

    connect_belt(run, hopper, assembler, inlet=west)
    connect_belt(run, assembler, output)
    cable_before = inv_counts(run.client).get("Cable", 0)
    connect_power(run, pole, (assembler, burner))
    cable_spent = cable_before - inv_counts(run.client).get("Cable", 0)
    if cable_spent != 2:
        raise McpError(f"The Courtyard's two power lines spent {cable_spent} Cable")
    for item, count in COURTYARD_INPUTS.items():
        result = run.mutate("transfer_machine_item", {
            **hopper["at"], "radius_m": 1, "slot": "storage",
            "item": item, "count": count, "to_machine": True,
        })
        if result["moved"] != count or result["machine"] != hopper["built"]:
            raise McpError(f"The Courtyard failed to load {count} {item}: {result}")
    stock_burner(run, burner, COURTYARD_FUEL)
    fuse = run.mutate("reset_power_fuse", {**pole_anchor(pole), "radius_m": 5})
    if fuse["isTripped"]:
        raise McpError(f"The Courtyard circuit tripped: {fuse}")

    produced = wait_for_storage(run, output, "Reinforced Iron Plate", 1, 90)
    status = machine_status_at(run.client, assembler["at"], assembler["built"])
    west, east, outlet = courtyard_ports(status, assembler)
    cabler = machine_status_at(run.client, PAVILION_CABLER["at"], PAVILION_CABLER["built"])
    reserve_after = storage_count(run, cache, FUEL)
    if (status["recipe"] != COURTYARD_RECIPE or not status["hasPower"] or cabler["isPaused"]
            or not (west["connected"] and outlet["connected"]) or east["connected"]
            or reserve - reserve_after != COURTYARD_FUEL):
        raise McpError("Could not verify the Courtyard's recipe, power, belts, fuel debit and restored Cable standby")
    after = inv_counts(run.client)
    costs = {item: before.get(item, 0) - after.get(item, 0) - COURTYARD_INPUTS.get(item, 0)
             for item in COURTYARD_FINISH_BUDGET}
    if any(not 0 <= cost <= COURTYARD_FINISH_BUDGET[item] - COURTYARD_INPUTS.get(item, 0)
           for item, cost in costs.items()):
        raise McpError(f"Unexpected Courtyard construction costs: {costs}")

    screenshot = run.viewport("courtyard_reinforced_plates")
    shot, images, failed = run.client.call_raw("capture_view", {
        "mode": "perspective", **point(-603, 2376, -12), "yaw": 15, "pitch": -30,
        "fov": 70, "max_width": 1280, "format": "jpeg", "quality": 84,
    })
    if failed or not images:
        raise McpError(f"Could not capture the Courtyard wing: {shot}")
    layout = "screenshots/courtyard_reinforced_plates_overview.jpg"
    (run.directory / layout).write_bytes(base64.b64decode(images[0]["data"]))
    return {
        "summary": f"The first Courtyard wing delivered {produced} Reinforced Iron Plate into storage",
        "assembler": assembler, "hopper": hopper, "freeInlet": {"x": east["cx"], "y": east["cy"], "z": east["cz"]},
        "buffer": output, "burner": burner, "pole": pole,
        "constructionCosts": costs, "inputs": COURTYARD_INPUTS,
        "reinforcedPlates": produced, "powerLineCableSpent": cable_spent,
        "biomassTransferred": COURTYARD_FUEL, "reserveBefore": reserve, "reserveAfter": reserve_after,
        "layoutEvidence": layout, "screenshot": screenshot,
        "save": run.save("factory_first_courtyard_reinforced_plates"),
    }


def supply_viaduct_wire(run, count):
    """Borrow Wire from the Copper Pavilion buffer and return the Biomass spent doing it.

    A Constructor on standby stops pulling from its input belt, so pausing the
    Cable wing lets new Wire collect in the upstream buffer. A marker file
    records that this harness owns the standby, so a run that resumes after an
    interruption restores Cable production instead of leaving it paused.
    """
    buffer = run.log["copper_pavilion"]["wireBuffer"]
    marker = pavilion_standby_marker()
    status = machine_status_at(run.client, PAVILION_CABLER["at"], PAVILION_CABLER["built"])
    if status["recipe"] != "Recipe_Cable_C":
        raise McpError(f"The Copper Pavilion Cable wing changed: {status}")
    if status["isPaused"] and not marker.exists():
        raise McpError(
            "The Pavilion's Cable Constructor is on standby without a Factory First marker. "
            "Inspect it, then restore the recovery save or restart it before borrowing Wire"
        )

    fuel = 0
    if storage_count(run, buffer, "Wire") < count:
        machine_status_at(run.client, PAVILION_BURNER["at"], PAVILION_BURNER["built"])
        if not status["isPaused"]:
            pause_pavilion_cable(run)
        fuel_pavilion_wire(run)
        fuel = PAVILION_BOOTSTRAP_FUEL
        deadline = time.monotonic() + WIRE_BOOTSTRAP_TIMEOUT
        while (available := storage_count(run, buffer, "Wire")) < count:
            if time.monotonic() >= deadline:
                raise McpError(f"The Copper Pavilion buffered {available} of {count} needed Wire")
            run.check_takeover()
            time.sleep(2)
    withdraw(run, buffer, "Wire", count)
    if marker.exists():
        set_pavilion_standby(run, False)
        marker.unlink()
    return fuel


def build_iron_viaduct_plates(run):
    iron = run.log["site_survey"]["resources"]["Iron Ore"][0]
    if iron["purity"] != "Normal" or math.hypot(iron["x"] + 541, iron["y"] - 2294) > 2:
        raise McpError(f"The Iron Viaduct needs its surveyed west iron node: {iron}")
    upper = [(-540, 2308), (-540, 2316)]
    lower = [(-540, y) for y in (2332, 2340, 2348, 2356)] + [(-548, 2340), (-548, 2348)]
    site = run.client.call("find_buildables", {
        "near_x": -540, "near_y": 2325, "near_z": -38, "radius_m": 40,
    })
    if site["totalMatches"]:
        raise McpError(f"The Iron Viaduct corridor is occupied: {site['items']}")
    if max(ground_z(run.client, *cell) for cell in upper + lower) > -37.75:
        raise McpError("Terrain rises into the surveyed Iron Viaduct deck")

    before = inv_counts(run.client)
    for item, required in {
        "Iron Plate": 70, "Iron Rod": 31, "Reinforced Iron Plate": 2, "Portable Miner": 1,
    }.items():
        if before.get(item, 0) < required:
            raise McpError(f"The Iron Viaduct needs {required} {item} on hand")
    concrete = max(0, 56 - before.get("Concrete", 0))
    wire = max(0, 36 - before.get("Wire", 0))
    cable = max(0, 12 - before.get("Cable", 0))
    pavilion_fuel = supply_viaduct_wire(run, wire) if wire else 0
    if concrete:
        withdraw(run, run.log["concrete_quarry"]["buffer"], "Concrete", concrete)
    if cable:
        withdraw(run, run.log["copper_pavilion"]["cableBuffer"], "Cable", cable)

    miner = run.place("Miner Mk.1", iron["x"], iron["y"], iron["z"], allow_synthetic_node_placement=True)
    miner_status = machine_status_at(run.client, miner["at"], miner["built"])
    port = next(socket for socket in miner_status["connections"] if socket["dir"] == "out")
    if not miner["nodeSnap"] or port["cy"] < iron["y"] + 6 or abs(port["cx"] - iron["x"]) > 2:
        raise McpError(f"The west iron miner did not snap with the surveyed outlet alignment: {miner}, {port}")

    # A pier supports the upper span. The straight belt downfeed crosses the gap.
    run.place("Foundation (4\u202fm)", -540, 2316, -36.5, flat_z=-36.5, grid=8)
    for cells, plane in ((upper, -34.0), (lower, -37.0)):
        for x, y in cells:
            run.place("Foundation (1\u202fm)", x, y, plane, flat_z=plane, grid=8)
    smelter = run.place("Smelter", -540, 2316, -33.4, flat_z=-33.49)
    press = run.place("Constructor", -540, 2335, -36.4, flat_z=-36.49)
    buffer = run.place("Storage Container", -540, 2351, -36.4, flat_z=-36.49)
    burner = run.place("Desc_GeneratorBiomass_Automated_C", -548, 2344, -36.4, flat_z=-36.49)
    pole = run.place("Power Pole Mk.1", -548, 2324)

    for actor, recipe in ((smelter, "Recipe_IngotIron_C"), (press, "Recipe_IronPlate_C")):
        run.mutate("set_recipe", {**actor["at"], "radius_m": 1, "recipe": recipe})
        status = machine_status_at(run.client, actor["at"], actor["built"])
        if status["recipe"] != recipe:
            raise McpError(f"The Iron Viaduct machine did not select {recipe}: {status}")
    for source, destination in ((miner, smelter), (smelter, press), (press, buffer)):
        connect_belt(run, source, destination)
    cable_before = inv_counts(run.client).get("Cable", 0)
    connect_power(run, pole, (miner, smelter, press, burner))
    cable_spent = cable_before - inv_counts(run.client).get("Cable", 0)
    if cable_spent != 4:
        raise McpError(f"The Viaduct's four power lines must consume four Cable: spent {cable_spent}")
    stock_burner(run, burner, 40)
    fuse = run.mutate("reset_power_fuse", {**pole_anchor(pole), "radius_m": 5})
    if fuse["isTripped"]:
        raise McpError(f"The Iron Viaduct circuit is tripped: {fuse}")

    plates = wait_for_storage(run, buffer, "Iron Plate", 6, 120)
    power = run.client.call("power_check", {"near_x": -540, "near_y": 2325, "radius_m": 40})
    generators = power["generators"]
    if len(generators) != 1 or generators[0]["capacity"] < 30 or not generators[0]["hasFuel"]:
        raise McpError(f"The Iron Viaduct has no verified 30 MW burner: {power}")
    after = inv_counts(run.client)
    costs = {item: before.get(item, 0) + added - after.get(item, 0) for item, added in {
        "Iron Plate": 0, "Iron Rod": 0, "Cable": cable, "Reinforced Iron Plate": 0,
        "Portable Miner": 0, "Concrete": concrete, "Wire": wire,
    }.items()}
    if any(count <= 0 for count in costs.values()):
        raise McpError(f"The Iron Viaduct did not deduct all expected construction materials: {costs}")

    screenshot = run.viewport("14-iron-viaduct-plates")
    shot, images, failed = run.client.call_raw("capture_view", {
        "mode": "perspective", **point(-580, 2328, -17), "yaw": 0, "pitch": -24,
        "fov": 75, "max_width": 1280, "format": "jpeg", "quality": 84,
    })
    if failed or not images:
        raise McpError(f"Could not capture the Iron Viaduct geometry: {shot}")
    layout = "screenshots/15-iron-viaduct-plate-downfeed.jpg"
    (run.directory / layout).write_bytes(base64.b64decode(images[0]["data"]))
    return {
        "summary": f"The raised iron smelter fed a lower plate line that delivered {plates} Iron Plates",
        "miner": miner, "smelter": smelter, "constructor": press, "buffer": buffer,
        "burner": burner, "pole": pole, "plates": plates, "power": power,
        "constructionCosts": costs, "wireWithdrawn": wire, "concreteWithdrawn": concrete, "cableWithdrawn": cable,
        "powerLineCableSpent": cable_spent,
        "biomassTransferred": {"ironViaduct": 40, "copperPavilion": pavilion_fuel},
        "layoutEvidence": layout, "screenshot": screenshot,
        "save": run.save("factory_first_iron_viaduct_plates"),
    }


VIADUCT_ROD_UPPER = [(-516, y) for y in (2308, 2316)]
VIADUCT_ROD_LOWER = [(-516, y) for y in (2332, 2340, 2348, 2356)] + [(-508, 2340), (-508, 2348)]
VIADUCT_ROD_BUDGET = {
    "Iron Plate": 75, "Iron Rod": 31, "Wire": 39, "Concrete": 57,
    "Cable": 13, "Reinforced Iron Plate": 2, "Portable Miner": 1,
}


def viaduct_rods_preflight(run):
    nodes = run.client.call("get_resource_nodes", {"resource": "Iron Ore", "limit": 2000})["nodes"]
    iron = next((node for node in nodes if node["resource"] == "Iron Ore"
                 and node["purity"] == "Normal" and not node["isDeposit"]
                 and math.hypot(node["x"] + 516.45, node["y"] - 2293.91) < 2), None)
    if not iron:
        raise McpError("The surveyed east iron node is unavailable")
    area = run.client.call("find_buildables", {
        "near_x": -516, "near_y": 2325, "near_z": -38, "radius_m": 48,
    })
    occupied = [actor for actor in area["items"] if -523 <= actor["x"] <= -503]
    if occupied:
        raise McpError(f"The east iron corridor is occupied: {occupied}")
    if max(ground_z(run.client, *cell) for cell in VIADUCT_ROD_UPPER + VIADUCT_ROD_LOWER) > -37.75:
        raise McpError("Terrain rises into the east Iron Viaduct deck")
    pose = run.client.call("get_player_state")["positionMeters"]
    if -530 <= pose["x"] <= -496 and 2280 <= pose["y"] <= 2370:
        raise McpError("The player is in the east Iron Viaduct work area")

    inventory = inv_counts(run.client)
    buffers = {
        "Iron Plate": run.log["iron_viaduct_plates"]["buffer"],
        "Concrete": run.log["concrete_quarry"]["buffer"],
        "Wire": run.log["copper_pavilion"]["wireBuffer"],
        "Cable": run.log["copper_pavilion"]["cableBuffer"],
    }
    withdrawals = {}
    for item, required in VIADUCT_ROD_BUDGET.items():
        need = required - inventory.get(item, 0)
        if need <= 0:
            continue
        available = storage_count(run, buffers[item], item) if item in buffers else 0
        if available < need:
            raise McpError(f"The east Iron Viaduct needs {required} {item}, with {available + required - need} available")
        withdrawals[item] = need
    fuel = run.log["starter_supply"]["fuelContainers"][0]
    if storage_count(run, fuel, FUEL) < 40:
        raise McpError("The east Iron Viaduct needs 40 starter Biomass")
    return iron, inventory, buffers, withdrawals


def build_iron_viaduct_rods(run):
    iron, before, buffers, withdrawals = viaduct_rods_preflight(run)
    for item, count in withdrawals.items():
        withdraw(run, buffers[item], item, count)

    miner = run.place("Miner Mk.1", iron["x"], iron["y"], iron["z"], allow_synthetic_node_placement=True)
    status = machine_status_at(run.client, miner["at"], miner["built"])
    port = next(socket for socket in status["connections"] if socket["dir"] == "out")
    if not miner["nodeSnap"] or port["cy"] < iron["y"] + 6 or abs(port["cx"] - iron["x"]) > 2:
        raise McpError(f"The east miner did not snap with the surveyed outlet alignment: {miner}, {port}")

    run.place("Foundation (4 m)", -516, 2316, -36.5, flat_z=-36.5, grid=8)
    for cells, plane in ((VIADUCT_ROD_UPPER, -34.0), (VIADUCT_ROD_LOWER, -37.0)):
        for x, y in cells:
            run.place("Foundation (1 m)", x, y, plane, flat_z=plane, grid=8)
    smelter = run.place("Smelter", -516, 2316, -33.4, flat_z=-33.49)
    constructor = run.place("Constructor", -516, 2335, -36.4, flat_z=-36.49)
    burner = run.place("Desc_GeneratorBiomass_Automated_C", -508, 2344, -36.4, flat_z=-36.49)
    north_pole = run.place("Power Pole Mk.1", -508, 2324)
    south_pole = run.place("Power Pole Mk.1", -508, 2356)
    for actor, recipe in ((smelter, "Recipe_IngotIron_C"), (constructor, "Recipe_IronRod_C")):
        run.mutate("set_recipe", {**actor["at"], "radius_m": 1, "recipe": recipe})
        status = machine_status_at(run.client, actor["at"], actor["built"])
        if status["recipe"] != recipe:
            raise McpError(f"The east Viaduct machine did not select {recipe}: {status}")

    connect_belt(run, miner, smelter)
    connect_belt(run, smelter, constructor)
    left, right = pole_anchor(north_pole), pole_anchor(south_pole)
    cable_before = inv_counts(run.client).get("Cable", 0)
    joined = run.mutate("wire", {
        **{f"{axis}1": value for axis, value in left.items()},
        **{f"{axis}2": value for axis, value in right.items()},
        "r1": 5, "r2": 5, "charge_from": "player",
    })
    if not joined["sameCircuit"] or joined.get("chargedFrom") != "player":
        raise McpError(f"The east Viaduct poles did not join: {joined}")
    connect_power(run, north_pole, (miner, smelter))
    connect_power(run, south_pole, (constructor, burner))
    cable_spent = cable_before - inv_counts(run.client).get("Cable", 0)
    if cable_spent != 5:
        raise McpError(f"The east Viaduct's five power lines spent {cable_spent} Cable")
    stock_burner(run, burner, 40)
    fuse = run.mutate("reset_power_fuse", {**left, "radius_m": 5})
    if fuse["isTripped"]:
        raise McpError(f"The east Viaduct circuit is tripped: {fuse}")

    # The second pole leaves a socket for Screws. Use the first native Rod for
    # the downstream storage when the opening inventory is one Rod short.
    rod_bootstrap = max(0, 10 - inv_counts(run.client).get("Iron Rod", 0))
    if rod_bootstrap:
        deadline = time.monotonic() + 120
        while True:
            status = machine_status_at(run.client, constructor["at"], constructor["built"])
            if inventory_item_count(status["outputInventory"], "Iron Rod") >= rod_bootstrap:
                break
            if time.monotonic() >= deadline:
                raise McpError(f"The Rod Constructor did not make {rod_bootstrap} Iron Rod")
            run.check_takeover()
            time.sleep(2)
        withdraw(run, constructor, "Iron Rod", rod_bootstrap, slot="output")

    buffer = run.place("Storage Container", -516, 2351, -36.4, flat_z=-36.49)
    connect_belt(run, constructor, buffer)
    rods = wait_for_storage(run, buffer, "Iron Rod", 5, 120)
    power = run.client.call("power_check", {"near_x": -510, "near_y": 2344, "radius_m": 15})
    if len(power["generators"]) != 1 or not power["generators"][0]["hasFuel"]:
        raise McpError(f"The east Viaduct burner has no verified fuel: {power}")
    after = inv_counts(run.client)
    costs = {item: before.get(item, 0) + withdrawals.get(item, 0)
             + (rod_bootstrap if item == "Iron Rod" else 0) - after.get(item, 0)
             for item in VIADUCT_ROD_BUDGET}
    if any(count <= 0 for count in costs.values()):
        raise McpError(f"The east Viaduct did not deduct all expected construction materials: {costs}")

    screenshot = run.viewport("16-iron-viaduct-rods")
    shot, images, failed = run.client.call_raw("capture_view", {
        "mode": "perspective", **point(-581, 2329, -7), "yaw": 0, "pitch": -24,
        "fov": 75, "max_width": 1280, "format": "jpeg", "quality": 84,
    })
    if failed or not images:
        raise McpError(f"Could not capture the Viaduct geometry: {shot}")
    layout = "screenshots/17-iron-viaduct-twin-spans.jpg"
    (run.directory / layout).write_bytes(base64.b64decode(images[0]["data"]))
    return {
        "summary": f"The east smelter downfed a Rod Constructor that delivered {rods} Iron Rods",
        "miner": miner, "smelter": smelter, "constructor": constructor, "buffer": buffer,
        "burner": burner, "pole": south_pole, "rods": rods, "power": power,
        "constructionCosts": costs, "withdrawals": withdrawals, "rodBootstrap": rod_bootstrap,
        "powerLineCableSpent": cable_spent, "biomassTransferred": 40,
        "layoutEvidence": layout, "screenshot": screenshot,
        "save": run.save("factory_first_iron_viaduct_rods"),
    }


SCREW_DECK = [(-516, y) for y in (2364, 2372, 2380, 2388)]
SCREW_BUDGET = {
    "Iron Plate": 30, "Iron Rod": 10, "Concrete": 20,
    "Cable": 9, "Reinforced Iron Plate": 2,
}
SCREW_FUEL = 40


def viaduct_screw_preflight(run):
    rods = run.log["iron_viaduct_rods"]
    source = rods["buffer"]
    status = machine_status_at(run.client, source["at"], source["built"])
    if not any(port["dir"] == "out" and not port["connected"] for port in status["connections"]):
        raise McpError("The east Rod storage outlet is already connected")
    area = run.client.call("find_buildables", {
        "near_x": -516, "near_y": 2376, "near_z": -36, "radius_m": 19,
    })
    if any(abs(actor["x"] + 516) < 6 and actor["y"] > 2360 for actor in area["items"]):
        raise McpError("The Screw extension footprint is occupied")
    if max(ground_z(run.client, x + edge, y) for x, y in SCREW_DECK for edge in (-4, 0, 4)) > -37.75:
        raise McpError("Terrain rises into the Screw extension deck")
    player = run.client.call("get_player_state")["positionMeters"]
    if -530 <= player["x"] <= -500 and 2340 <= player["y"] <= 2400:
        raise McpError("The player is in the Screw extension work area")
    burner = rods["burner"]
    power = run.client.call("power_check", {
        **{f"near_{axis}": value for axis, value in burner["at"].items()}, "radius_m": 6,
    })
    generators = power["generators"]
    if len(generators) != 1 or generators[0]["capacity"] < 17:
        raise McpError(f"The east burner cannot power the four-machine circuit: {power}")
    buffers = {
        "Iron Plate": run.log["iron_viaduct_plates"]["buffer"],
        "Iron Rod": source,
        "Concrete": run.log["concrete_quarry"]["buffer"],
        "Cable": run.log["copper_pavilion"]["cableBuffer"],
    }
    inventory = inv_counts(run.client)
    withdrawals = {}
    for item, required in SCREW_BUDGET.items():
        need = required - inventory.get(item, 0)
        reserve = 2 if item == "Iron Rod" else 0
        if need > 0 or reserve:
            buffered = storage_count(run, buffers[item], item) if item in buffers else 0
            if buffered < max(0, need) + reserve:
                raise McpError(f"The Screw extension needs {required} {item} plus {reserve} buffered for startup")
        if need > 0:
            withdrawals[item] = need
    if storage_count(run, run.log["starter_supply"]["fuelContainers"][0], FUEL) < SCREW_FUEL:
        raise McpError(f"The Screw extension needs {SCREW_FUEL} starter Biomass")
    return inventory, buffers, withdrawals


def build_iron_viaduct_screws(run):
    before, buffers, withdrawals = viaduct_screw_preflight(run)
    rods = run.log["iron_viaduct_rods"]
    for item, count in withdrawals.items():
        withdraw(run, buffers[item], item, count)
    for x, y in SCREW_DECK:
        run.place("Foundation (1\u202fm)", x, y, -37, flat_z=-37, grid=8)
    constructor = run.place("Constructor", -516, 2367, -36.4, flat_z=-36.49)
    buffer = run.place("Storage Container", -516, 2383, -36.4, flat_z=-36.49)
    recipe = "Recipe_Screw_C"
    run.mutate("set_recipe", {**constructor["at"], "radius_m": 1, "recipe": recipe})
    if machine_status_at(run.client, constructor["at"], constructor["built"])["recipe"] != recipe:
        raise McpError("The extension Constructor did not select the Screw recipe")

    cable_before = inv_counts(run.client).get("Cable", 0)
    connect_power(run, rods["pole"], (constructor,))
    cable_spent = cable_before - inv_counts(run.client).get("Cable", 0)
    if cable_spent != 1:
        raise McpError(f"The Screw extension Power Line spent {cable_spent} Cable")
    stock_burner(run, rods["burner"], SCREW_FUEL)
    fuse = run.mutate("reset_power_fuse", {**pole_anchor(rods["pole"]), "radius_m": 5})
    if fuse["isTripped"]:
        raise McpError(f"The east Viaduct circuit is tripped: {fuse}")
    connect_belt(run, rods["buffer"], constructor)
    connect_belt(run, constructor, buffer)
    screws = wait_for_storage(run, buffer, "Screws", 4, 90)
    status = machine_status_at(run.client, constructor["at"], constructor["built"])
    if not status["hasPower"] or not all(port["connected"] for port in status["connections"]):
        raise McpError(f"The Screw Constructor lost power or a belt: {status}")
    after = inv_counts(run.client)
    costs = {item: before.get(item, 0) + withdrawals.get(item, 0) - after.get(item, 0)
             for item in SCREW_BUDGET}
    if any(not 0 < count <= SCREW_BUDGET[item] for item, count in costs.items()):
        raise McpError(f"Unexpected Screw extension construction costs: {costs}")
    screenshot = run.viewport("18-iron-viaduct-screws")
    shot, images, failed = run.client.call_raw("capture_view", {
        "mode": "perspective", **point(-563, 2367, -12), "yaw": 0, "pitch": -26,
        "fov": 75, "max_width": 1280, "format": "jpeg", "quality": 84,
    })
    if failed or not images:
        raise McpError(f"Could not capture the Screw extension: {shot}")
    layout = "screenshots/19-iron-viaduct-screw-extension.jpg"
    (run.directory / layout).write_bytes(base64.b64decode(images[0]["data"]))
    return {
        "summary": f"The east Rod buffer fed the lower extension and delivered {screws} Screws",
        "constructor": constructor, "buffer": buffer, "screws": screws,
        "constructionCosts": costs, "withdrawals": withdrawals,
        "powerLineCableSpent": cable_spent, "biomassTransferred": SCREW_FUEL,
        "layoutEvidence": layout, "screenshot": screenshot,
        "save": run.save("factory_first_iron_viaduct_screws"),
    }


def rod_stockpile_preflight(run):
    run.guard()
    viaduct = run.log["iron_viaduct"]
    screw = viaduct["constructor"]
    rods = run.log["iron_viaduct_rods"]["constructor"]
    player = run.client.call("get_player_state")["positionMeters"]
    if -530 <= player["x"] <= -500 and 2325 <= player["y"] <= 2400:
        raise McpError("The player is in the east Viaduct work area")
    screws = storage_count(run, viaduct["buffer"], "Screws")
    if screws < 500:
        raise McpError(f"The east buffer has {screws} of 500 required Screws")
    rod_status = machine_status_at(run.client, rods["at"], rods["built"])
    screw_status = machine_status_at(run.client, screw["at"], screw["built"])
    for status, recipe in ((rod_status, "Recipe_IronRod_C"), (screw_status, "Recipe_Screw_C")):
        if status["recipe"] != recipe or not all(port["connected"] for port in status["connections"]):
            raise McpError(f"The east span no longer has the recorded recipe and connections: {status}")
    if rod_status["isPaused"]:
        raise McpError("The Rod Constructor must be out of standby to stockpile Rods")
    needs_power = not rod_status["hasPower"]
    if needs_power:
        burner = run.log["iron_viaduct_rods"]["burner"]
        machine_status_at(run.client, burner["at"], burner["built"])
        cache = run.log["starter_supply"]["fuelContainers"][0]
        available = storage_count(run, cache, FUEL)
        if available < ROD_STOCKPILE_FUEL:
            raise McpError(f"The starter cache has {available} of {ROD_STOCKPILE_FUEL} Biomass for the east burner")
    return screws, screw_status["isPaused"], needs_power


def part_assembly_schematic(run):
    catalog = run.client.call("list_schematics", {"type": "milestone", "query": PART_ASSEMBLY})["schematics"]
    milestone = next((row for row in catalog if row["class"] == PART_ASSEMBLY), None)
    if milestone is None:
        raise McpError("The live Part Assembly schematic is unavailable")
    return milestone


def part_assembly_plan(run):
    run.guard()
    hub = run.client.call("get_progression")["hub"]
    if not hub["tradingPostBuilt"] or not hub["isShipAtTradingPost"]:
        raise McpError("The Part Assembly payment needs a built HUB and a returned freighter")
    if hub.get("activeSchematic") and hub["activeSchematic"]["class"] != PART_ASSEMBLY:
        raise McpError("The HUB has another milestone selected")
    milestone = part_assembly_schematic(run)
    if milestone["purchased"] or milestone["paidOffCost"] or not milestone["remainingCost"]:
        raise McpError("Part Assembly needs an unpaid native milestone for a complete factory payment receipt")
    costs = {row["item"]: row["count"] for row in milestone["remainingCost"]}
    buffers = {
        "Iron Plate": run.log["iron_viaduct_plates"]["buffer"],
        "Iron Rod": run.log["iron_viaduct_rods"]["buffer"],
        "Screws": run.log["iron_viaduct"]["buffer"],
        "Cable": run.log["copper_pavilion"]["cableBuffer"],
    }
    if costs.keys() != buffers.keys() or min(costs.values()) <= 0:
        raise McpError(f"Unexpected Part Assembly costs: {costs}")
    screw = run.log["iron_viaduct"]["constructor"]
    position = run.client.call("get_player_state")["positionMeters"]
    for location in [hub["location"], screw["at"], *(actor["at"] for actor in buffers.values())]:
        if math.dist([position[axis] for axis in ("x", "y", "z")],
                     [location[axis] for axis in ("x", "y", "z")]) < 12:
            raise McpError("The player is near a Part Assembly material source or the HUB")

    inventory = inv_counts(run.client)
    withdrawals = []
    for item, cost in costs.items():
        actor = buffers[item]
        stored = storage_count(run, actor, item)
        short = max(0, cost - inventory.get(item, 0))
        if item == "Iron Rod" and short > stored:
            status = machine_status_at(run.client, screw["at"], screw["built"])
            if status["isPaused"] and status["recipe"] == "Recipe_Screw_C":
                buffered_input = inventory_item_count(status["inputInventory"], item)
                count = min(short - stored, buffered_input)
                if count:
                    withdrawals.append((screw, item, count, "input"))
                    short -= count
        if short > stored:
            available = cost - (short - stored)
            raise McpError(f"Part Assembly has {available} of {cost} {item}")
        if short:
            withdrawals.append((actor, item, short, "storage"))
    return costs, withdrawals


def reconcile_part_assembly(run, attempt, check_only=False):
    """Prove a stopped Part Assembly attempt already paid and launched, without paying again."""
    try:
        return _reconcile_part_assembly(run, attempt)
    except (KeyError, TypeError, IndexError, AttributeError) as error:
        raise McpError(f"The held Part Assembly attempt or its receipts are incomplete: {error!r}") from error


def _reconcile_part_assembly(run, attempt):
    mutations = list(attempt.get("mutations") or [])
    # An earlier reconcile may have saved the receipt checkpoint before stopping; it is safe to retry.
    receipt_save = {"tool": "save_game", "args": {"name": "factory_first_part_assembly"}}
    while mutations and {key: mutations[-1].get(key) for key in receipt_save} == receipt_save:
        mutations.pop()
    tools = [row["tool"] for row in mutations]
    if (len(tools) < 3 or {key: mutations[0].get(key) for key in ("tool", "args")}
            != {"tool": "save_game", "args": {"name": attempt["recoverySave"]}}
            or any(tool != "transfer_machine_item" for tool in tools[1:-2])
            or tools[-2:] != ["select_milestone", "submit_milestone"]
            or mutations[-2]["args"] != {"schematic": PART_ASSEMBLY}
            or mutations[-1]["args"] != {"schematic": PART_ASSEMBLY, "from_player_inventory": True, "launch": True}):
        raise McpError(
            "The held attempt is not a Part Assembly payment (recovery save, factory withdrawals, "
            f"select, launch) that stopped after submission: {tools}"
        )
    paid = mutations[-1].get("result")
    if paid is not None and (
            paid.get("class") != PART_ASSEMBLY or paid.get("refundedItems") != 0
            or paid.get("shipAtTradingPost") is not False
            or not all(paid.get(key) is True for key in ("fromPlayerInventory", "isPaidOff", "purchased", "launched"))):
        raise McpError(f"The held submission reply does not show a launched payment: {paid}")

    screw = run.log["iron_viaduct"]["constructor"]
    sources = {
        ("Iron Plate", "storage"): run.log["iron_viaduct_plates"]["buffer"],
        ("Iron Rod", "storage"): run.log["iron_viaduct_rods"]["buffer"],
        ("Iron Rod", "input"): screw,
        ("Screws", "storage"): run.log["iron_viaduct"]["buffer"],
        ("Cable", "storage"): run.log["copper_pavilion"]["cableBuffer"],
    }
    withdrawn, actual = {}, {}
    for row in mutations[1:-2]:
        args = row["args"]
        actor = sources.get((args.get("item"), args.get("slot")))
        if (actor is None or args.get("to_machine") is not False or args.get("radius_m") != 1
                or {axis: args.get(axis) for axis in ("x", "y", "z")} != actor["at"]
                or not isinstance(args.get("count"), int) or args["count"] <= 0):
            raise McpError(f"The held attempt withdrew from outside the recorded factory buffers: {args}")
        moved = row.get("result")
        if moved is not None and (moved.get("moved") != args["count"] or moved.get("machine") != actor["built"]):
            raise McpError(f"A held withdrawal did not move what it requested: {moved}")
        withdrawn[args["item"]] = withdrawn.get(args["item"], 0) + args["count"]
        source = actual.setdefault("screwConstructorInput" if args["slot"] == "input" else "storage", {})
        source[args["item"]] = source.get(args["item"], 0) + args["count"]

    run.guard()
    milestone = part_assembly_schematic(run)
    if milestone.get("purchased") is not True:
        raise McpError("Part Assembly is not purchased in the native schematic catalog; restore the recovery save instead")
    costs = {row["item"]: row["count"] for row in milestone["cost"]}
    if costs.keys() != {item for item, _ in sources} or any(withdrawn.get(item, 0) > count for item, count in costs.items()):
        raise McpError(f"The held withdrawals {withdrawn} do not fit the native Part Assembly cost {costs}")
    active = run.client.call("get_progression")["hub"].get("activeSchematic") or {}
    if active.get("class") == PART_ASSEMBLY:
        raise McpError("The HUB still has Part Assembly selected")
    # The harness confirmed the player held the full cost before submitting, and the native
    # payment takes at most the cost. Zero left now means each debit was exactly the cost.
    inventory = inv_counts(run.client)
    leftover = {item: inventory.get(item, 0) for item in costs if inventory.get(item, 0)}
    if leftover:
        raise McpError(f"The player now holds Part Assembly materials, so the exact debit is unproven: {leftover}")
    return {
        "summary": (
            "Reconciled the launched Part Assembly payment from native factory materials "
            "without paying again"
        ),
        "costs": costs, "withdrawals": actual, "schematic": PART_ASSEMBLY,
        "reconciledFrom": attempt["id"],
        **({"freighterReturnSeconds": paid["timeUntilShipReturn"]} if paid and "timeUntilShipReturn" in paid else {}),
    }


def reconcile_courtyard_plates(run, attempt, check_only=False):
    """Finish the first Courtyard wing from a hold that stopped at its first hopper.

    Only the held shape of attempt 7418f345 qualifies: recovery save, factory withdrawals, the
    Pavilion Cable restart, the paid deck and Assembler, and one hopper the game refused. The paid
    actors are kept, nothing is rebuilt, and every new change is appended to the same hold, so a
    second stop is refused here and left to an operator.
    """
    try:
        plan = _courtyard_recovery_plan(run, attempt)
    except (KeyError, TypeError, IndexError, AttributeError) as error:
        raise McpError(f"The held Courtyard attempt or its receipts are incomplete: {error!r}") from error
    evidence = {
        "summary": "The held Courtyard deck and Assembler can be finished with the revised hopper and output",
        "reconciledFrom": attempt["id"], "shellCosts": COURTYARD_SHELL_COST,
        "heldWithdrawals": plan["held"], "topUp": plan["topUp"], "placements": plan["placements"],
    }
    if check_only:
        return evidence
    for item, count in plan["topUp"].items():
        withdraw(run, plan["buffers"][item], item, count)
    before = inv_counts(run.client)
    outcome = finish_courtyard_plates(run, plan["assembler"], plan["cache"], plan["reserve"], before)
    return {
        **outcome,
        "summary": f"{outcome['summary']}, finishing the held deck and Assembler without rebuilding them",
        "constructionCosts": courtyard_total_costs(COURTYARD_SHELL_COST, outcome["constructionCosts"]),
        "withdrawals": courtyard_total_costs(plan["held"], plan["topUp"]),
        "reconciledFrom": attempt["id"],
    }


def _courtyard_recovery_plan(run, attempt):
    mutations = list(attempt.get("mutations") or [])
    deck = len(COURTYARD_DECK)
    buffers = courtyard_buffers(run)
    expected_tools = (["save_game"] + ["transfer_machine_item"] * (len(mutations) - deck - 4)
                      + ["configure_machine"] + ["build"] * (deck + 2))
    tools = [row.get("tool") for row in mutations]
    if (len(mutations) < deck + 5 or tools != expected_tools
            or mutations[0]["args"] != {"name": attempt["recoverySave"]}):
        raise McpError(
            "The held attempt is not a Courtyard build (recovery save, factory withdrawals, Cable restart, "
            f"deck, Assembler) that stopped at its first hopper: {tools}"
        )
    withdrawals = mutations[1:-deck - 3]
    restart, foundations = mutations[-deck - 3], mutations[-deck - 2:-2]
    assembler_row, hopper_row = mutations[-2], mutations[-1]

    held = {}
    for row in withdrawals:
        args, moved = row["args"], row.get("result") or {}
        item = args.get("item")
        actor = buffers.get(item)
        if (actor is None or args.get("slot") != "storage" or args.get("to_machine") is not False
                or args.get("radius_m") != 1 or {axis: args.get(axis) for axis in ("x", "y", "z")} != actor["at"]
                or not isinstance(args.get("count"), int) or args["count"] <= 0):
            raise McpError(f"The held attempt withdrew from outside the recorded factory buffers: {args}")
        if moved.get("moved") != args["count"] or moved.get("machine") != actor["built"]:
            raise McpError(f"A held withdrawal has no native reply moving what it requested: {row}")
        held[item] = held.get(item, 0) + args["count"]
    if held.keys() != COURTYARD_FINISH_BUDGET.keys() or any(
            count > COURTYARD_FIRST_ATTEMPT_BUDGET[item] for item, count in held.items()):
        raise McpError(f"The held withdrawals {held} are not the first attempt's Courtyard materials")

    if (restart["args"] != {**PAVILION_CABLER["at"], "radius_m": 1, "standby": False}
            or (restart.get("result") or {}).get("standby") is not False):
        raise McpError(f"The held attempt did not restart the Pavilion Cable Constructor: {restart}")
    for (x, y), row in zip(COURTYARD_DECK, foundations):
        reply = row.get("result") or {}
        if (row["args"] != {"query": "Foundation (1\u202fm)", **point(x, y, COURTYARD_FLOOR),
                            "flat_z": COURTYARD_FLOOR, "grid": 8}
                or reply.get("built") != "lightweight-instance" or reply.get("extraCostDeducted") != 7):
            raise McpError(f"A held deck tile does not match the surveyed paid deck: {row}")
    surface = point(*COURTYARD_ASSEMBLER, COURTYARD_SURFACE)
    reply = assembler_row.get("result") or {}
    if (assembler_row["args"] != {"query": "Assembler", **surface, "flat_z": COURTYARD_SURFACE}
            or reply.get("built") != "Build_AssemblerMk1_C" or reply.get("extraCostDeducted") != 22):
        raise McpError(f"The held Assembler placement does not match the paid Assembler: {assembler_row}")
    if (hopper_row["args"].get("query") != "Storage Container"
            or "built" in (hopper_row.get("result") or {})):
        raise McpError(f"The held attempt did not stop at a refused hopper: {hopper_row}")
    assembler = {"built": reply["built"], "at": reply["at"]}

    run.guard()
    courtyard_player_clear(run)
    area = run.client.call("find_buildables", COURTYARD_AREA)
    items = area.get("items") or []
    if (area.get("totalMatches") != 1 or len(items) != 1 or items[0].get("class") != assembler["built"]
            or (round(items[0]["x"]), round(items[0]["y"])) != COURTYARD_ASSEMBLER):
        raise McpError(f"The Courtyard holds more or less than the held Assembler: {items}")
    tiles = run.client.call("lightweight_list", {"x": -564, "y": 2388, "z": COURTYARD_FLOOR, "radius_m": 26})
    placed = sorted((round(tile["x"]), round(tile["y"])) for tile in tiles.get("items") or []
                    if tile.get("cls") == "Build_Foundation_8x1_01_C" and abs(tile["z"] - COURTYARD_FLOOR) < 0.1)
    if tiles.get("total") != deck or placed != sorted(COURTYARD_DECK):
        raise McpError(f"The Courtyard deck is not the held {deck} paid tiles: {tiles}")
    status = machine_status_at(run.client, assembler["at"], assembler["built"])
    courtyard_ports(status, assembler)
    if status.get("recipe") or any(port["connected"] for port in status["connections"]):
        raise McpError(f"The held Assembler already has a recipe or belts: {status}")
    cabler = machine_status_at(run.client, PAVILION_CABLER["at"], PAVILION_CABLER["built"])
    if cabler["isPaused"] or cabler["recipe"] != "Recipe_Cable_C" or pavilion_standby_marker().exists():
        raise McpError("The Pavilion Cable Constructor is no longer released as the held attempt left it")

    # The first attempt withdrew exactly what the player lacked, so these are its exact leftovers.
    expected = {item: COURTYARD_FIRST_ATTEMPT_BUDGET[item] - COURTYARD_SHELL_COST.get(item, 0) for item in held}
    inventory = inv_counts(run.client)
    actual = {item: inventory.get(item, 0) for item in expected}
    if actual != expected:
        raise McpError(f"The player's Courtyard materials changed since the hold ({actual}, expected {expected})")
    top_up = courtyard_withdrawals(run, buffers, inventory, COURTYARD_FINISH_BUDGET)
    cache, reserve = courtyard_fuel_reserve(run)

    placements = []
    for query, (x, y) in COURTYARD_PLACEMENTS:
        check = run.client.call("build", {
            "query": query, **point(x, y, COURTYARD_SURFACE), "flat_z": COURTYARD_SURFACE, "dry_run": True,
        })
        if check.get("dryRun") is not True or check.get("valid") is not True:
            raise McpError(f"The game would refuse the revised {query} at {(x, y)}: {check}")
        placements.append({"query": query, "x": x, "y": y, "reasons": check.get("reasons", "")})
    return {
        "assembler": assembler, "buffers": buffers, "held": held, "topUp": top_up,
        "cache": cache, "reserve": reserve, "placements": placements,
    }


def reconcile_courtyard_batch(run, attempt, check_only=False):
    """Record a Courtyard batch whose feed landed but whose output outlived the first wait.

    The hold must be exactly the recovery save, an optional recipe switch and one native withdrawal
    and hopper deposit per ingredient, each with its native reply. The batch is then verified in
    place, read only: hopper and Assembler drained and the output buffer at exactly the target.
    Nothing is fed again and no save is loaded.
    """
    try:
        batch, courtyard = _courtyard_batch_hold(run, attempt)
    except (KeyError, TypeError, IndexError, AttributeError, ValueError) as error:
        raise McpError(f"The held Courtyard batch or its receipts are incomplete: {error!r}") from error
    run.guard()
    output = verify_courtyard_batch(run, courtyard, batch["feed"], batch["item"], batch["target"],
                                    batch["recipe"], COURTYARD_RECONCILE_WAIT)
    evidence = {
        "summary": (f"Verified the held Courtyard batch drained to {output} {batch['item']} in native "
                    "storage from its recorded Viaduct feed, without feeding it again"),
        "inputs": batch["feed"], "bufferBefore": batch["before"][batch["item"]], "bufferAfter": output,
        "target": batch["target"], "reconciledFrom": attempt["id"],
    }
    if check_only:
        return evidence
    return {
        **evidence,
        "screenshot": run.viewport(batch["checkpoint"]),
        "save": run.save(f"factory_first_{batch['checkpoint']}"),
    }


def _courtyard_batch_hold(run, attempt):
    batch = COURTYARD_BATCHES[attempt["node"]]
    courtyard = run.log["courtyard_reinforced_plates"]
    hopper, machine = courtyard["hopper"], courtyard["assembler"]
    sources = courtyard_buffers(run)
    mutations = list(attempt.get("mutations") or [])
    # An earlier reconcile may have saved the receipt checkpoint before stopping; it is safe to retry.
    receipt = {"tool": "save_game", "args": {"name": f"factory_first_{batch['checkpoint']}"}}
    while mutations and {key: mutations[-1].get(key) for key in receipt} == receipt:
        mutations.pop()
    expected = [{"tool": "save_game", "args": {"name": attempt["recoverySave"]}}]
    if batch.get("setRecipe"):
        expected.append({"tool": "set_recipe", "args": {**machine["at"], "radius_m": 1, "recipe": batch["recipe"]}})
    for item, count in batch["feed"].items():
        expected += [
            {"tool": "transfer_machine_item", "args": {
                **sources[item]["at"], "radius_m": 1, "slot": "storage", "item": item,
                "count": count, "to_machine": False}},
            {"tool": "transfer_machine_item", "args": {
                **hopper["at"], "radius_m": 1, "slot": "storage", "item": item, "count": count}},
        ]
    if [{key: row.get(key) for key in ("tool", "args")} for row in mutations] != expected:
        raise McpError(
            "The held attempt is not a complete Courtyard batch feed (recovery save, "
            f"{'recipe, ' if batch.get('setRecipe') else ''}one withdrawal and hopper deposit per ingredient): "
            f"{[row.get('tool') for row in mutations]}"
        )
    saved = mutations[0].get("result") or {}
    if (saved.get("ok") is not True or saved.get("sessionName") != SESSION
            or saved.get("saveName") != attempt["recoverySave"]):
        raise McpError(f"The held recovery save has no successful native reply: {saved}")
    rows = mutations[1:]
    if batch.get("setRecipe"):
        switched = rows[0].get("result") or {}
        if (switched.get("recipeSet") is not True or switched.get("recipe") != batch["recipe"]
                or switched.get("machine") != machine["built"]):
            raise McpError(f"The held recipe switch has no successful native reply: {rows[0]}")
        rows = rows[1:]
    for (item, count), taken, given in zip(batch["feed"].items(), rows[::2], rows[1::2]):
        out, into = taken.get("result") or {}, given.get("result") or {}
        if (out.get("moved") != count or out.get("requested") != count or out.get("item") != item
                or out.get("machine") != sources[item]["built"]):
            raise McpError(f"The held {item} withdrawal has no native reply moving exactly {count}: {taken}")
        # The hopper was empty before the feed and the deposit returned the player to their own count.
        if (into.get("moved") != count or into.get("requested") != count or into.get("item") != item
                or into.get("machine") != hopper["built"] or into.get("machineCount") != count
                or into.get("playerCount") != out.get("playerCount", -1) - count):
            raise McpError(f"The held {item} deposit has no native reply placing exactly {count} in the hopper: {given}")
    return batch, courtyard


RECONCILERS = {
    "part_assembly": reconcile_part_assembly,
    "courtyard_reinforced_plates": reconcile_courtyard_plates,
    "bootstrap_courtyard_plates": reconcile_courtyard_batch,
    "bootstrap_courtyard_rotors": reconcile_courtyard_batch,
}


def reconcile_attempt(run, attempt, attempt_file, *, check_only=False):
    """Record a receipt for a held attempt whose game change already landed."""
    name = attempt["node"]
    reconciler = RECONCILERS.get(name)
    if reconciler is None:
        raise McpError(f"{name} has no forward reconciliation; inspect and restore the recovery save")
    if attempt.get("worldId") != run.world_id:
        raise McpError(f"The held attempt ran in world {attempt.get('worldId')}, but world {run.world_id} is loaded")
    if not check_only:
        # A reconciler that still builds appends each change to the same hold.
        run.attempt, run.attempt_file = attempt, attempt_file
    evidence = reconciler(run, attempt, check_only=check_only)
    if check_only:
        return evidence
    outcome = dict(evidence)
    if not outcome.get("screenshot"):
        outcome["screenshot"] = run.viewport(name)
    if not outcome.get("save"):
        outcome["save"] = run.save(f"factory_first_{name}")
    run.guard()
    outcome["attemptId"] = attempt["id"]
    outcome["reconciled"] = True
    run.record(name, outcome)
    attempt_file.unlink()
    return outcome


def run_step(run, node, attempt_file=None):
    name = node["id"]
    if node["status"] != "implemented":
        raise McpError(f"The council or live verification has not prepared {name} yet")
    scenario = getattr(run, node["scenario"], None)
    if name == "courtyard_reinforced_plates":
        plan = courtyard_plates_preflight(run)
        scenario = lambda: build_courtyard_plates(run, plan)
    elif name == "bootstrap_courtyard_plates":
        plan = courtyard_plate_batch_plan(run)
        scenario = lambda: bootstrap_courtyard_plates(run, plan)
    elif name == "bootstrap_courtyard_rotors":
        plan = courtyard_rotor_batch_plan(run)
        scenario = lambda: bootstrap_courtyard_rotors(run, plan)
    elif name == "restore_courtyard_supply":
        plan = courtyard_supply_plan(run)
        scenario = lambda: restore_courtyard_supply(run, plan)
    elif node["scenario"] == "refill_campaign_supply":
        plan = courtyard_supply_plan(run, repeat=True)
        scenario = lambda: restore_courtyard_supply(run, plan, checkpoint=name, repeat=True)
    elif name == "stockpile_viaduct_rods":
        rod_stockpile_preflight(run)
    elif name == "start_courtyard_wire":
        courtyard_wire_preflight(run)
    elif name == "part_assembly":
        part_assembly_plan(run)
    if scenario is None:
        raise McpError(f"The council or live verification has not prepared {name} yet")
    if attempt_file is not None:
        run.check_takeover()
    attempt = {}
    if attempt_file is not None:
        attempt_id = uuid.uuid4().hex
        attempt = {
            "id": attempt_id,
            "node": name,
            "worldId": run.world_id,
            "startedAt": datetime.now(ZoneInfo("America/Denver")).isoformat(timespec="seconds"),
            "recoverySave": f"factory_first_before_{name}_{attempt_id[:8]}",
        }
        write_json(attempt_file, attempt)
        run.attempt, run.attempt_file = attempt, attempt_file
    try:
        if attempt:
            run.save(attempt["recoverySave"])
        outcome = scenario()
        if attempt:
            if not outcome.get("screenshot") or not outcome.get("save"):
                raise McpError("Scheduled steps must produce a save and a viewport screenshot")
            run.guard()
            run.check_takeover()
            outcome["attemptId"] = attempt["id"]
        run.record(name, outcome)
    except Exception as error:
        mutations = attempt.get("mutations", [])
        if (isinstance(error, PlayerAreaBusy) and attempt
                and all(row["tool"] == "save_game" and row.get("result", {}).get("ok") for row in mutations)):
            attempt_file.unlink()
        else:
            run.record_attempt(name, error)
        raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--journal-dir", type=pathlib.Path, required=True)
    operation = parser.add_mutually_exclusive_group(required=True)
    operation.add_argument("--node", action="append")
    operation.add_argument("--add-biomass", type=int)
    operation.add_argument("--status", action="store_true", help="read the graph and private journal without contacting the game")
    operation.add_argument("--next", action="store_true", help="run at most one verified-ready step, with unattended guards")
    operation.add_argument("--acknowledge-interruption", metavar="NODE",
                           help="release the hold after inspecting and recovering the named attempt")
    operation.add_argument("--reconcile-interruption", metavar="NODE",
                           help="record a receipt for a held attempt whose game change already landed")
    parser.add_argument("--refill", action="store_true", help="with --next, top up clear commissioned circuits")
    parser.add_argument("--check-only", action="store_true",
                        help="with --reconcile-interruption, verify the evidence without saving or recording")
    args = parser.parse_args()
    if args.check_only and args.reconcile_interruption is None:
        parser.error("--check-only requires --reconcile-interruption")
    if args.refill and not args.next:
        parser.error("--refill requires --next")
    nodes = parse_capabilities(GRAPH)
    attempt_file = STATE_DIR / "attempt.json"
    pause_file = STATE_DIR / "pause"
    if args.status:
        if not args.journal_dir.is_dir():
            raise McpError(f"Journal directory is missing: {args.journal_dir}")
        status = campaign_status(nodes, read_json(args.journal_dir / "game-receipts.json"),
                                 read_json(attempt_file), pause_file.exists())
        print(json.dumps(status, indent=2))
        return

    args.journal_dir.mkdir(parents=True, exist_ok=True)
    (args.journal_dir / "screenshots").mkdir(exist_ok=True)
    lock_path = pathlib.Path(tempfile.gettempdir()) / f"satisfactory-factory-first-{os.getuid()}.lock"
    with lock_path.open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        receipts = read_json(args.journal_dir / "game-receipts.json")
        status = campaign_status(nodes, receipts, read_json(attempt_file), pause_file.exists())
        interruption = status["interruption"]
        if args.acknowledge_interruption is not None:
            if not interruption or interruption["node"] != args.acknowledge_interruption:
                raise McpError("The named step has no unresolved attempt in this journal")
            attempt_file.unlink()
            print(f"Released the inspected hold for {args.acknowledge_interruption}")
            return
        if args.reconcile_interruption is not None:
            if not interruption or interruption["node"] != args.reconcile_interruption:
                raise McpError("The named step has no unresolved attempt in this journal")
            run = FactoryRun(args.journal_dir)
            result = reconcile_attempt(run, interruption, attempt_file, check_only=args.check_only)
            print(json.dumps(result, indent=2))
            return
        if interruption:
            raise McpError(f"Inspect the unfinished attempt or find its saved receipt before continuing: {interruption}")
        if args.next:
            if status["paused"]:
                raise McpError(f"Campaign paused by {pause_file}")
            if status["openingReceiptsMissing"]:
                raise McpError(f"Complete the opening steps manually: {status['openingReceiptsMissing']}")
            if args.refill and "restore_courtyard_supply" not in status["verified"]:
                raise McpError("Commission and verify the five supply circuits before a repeat refill")
            if not status["next"] and not args.refill:
                print(json.dumps(status, indent=2))
                return
            STATE_DIR.mkdir(parents=True, exist_ok=True)
            if args.refill:
                node = {"id": f"refill_{uuid.uuid4().hex[:8]}", "status": "implemented",
                        "scenario": "refill_campaign_supply"}
            else:
                node = next(node for node in nodes if node["id"] == status["next"])
            run = FactoryRun(args.journal_dir, unattended=True,
                             actor_scoped=node["scenario"] in SCOPED_SCENARIOS)
            run_step(run, node, attempt_file)
            return

        run = FactoryRun(args.journal_dir)
        if args.add_biomass is not None:
            run.add_biomass(args.add_biomass)
            return
        known = {node["id"] for node in nodes}
        if set(args.node) - known:
            raise McpError(f"Unknown Factory First nodes: {sorted(set(args.node) - known)}")
        for node in topo_sort(nodes, set(args.node)):
            if node["id"] in run.log:
                continue
            run_step(run, node)


if __name__ == "__main__":
    try:
        main()
    except (McpError, OSError, ValueError) as exc:
        print(f"Factory First paused: {exc}", file=sys.stderr)
        raise SystemExit(1)
