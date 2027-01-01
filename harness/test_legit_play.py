"""Offline tests for the tool metadata consumed by paid-play clients."""

import json
from pathlib import Path
import re
import unittest

TOOLS_CPP = Path(__file__).resolve().parents[1] / "Source/SatisfactoryMCP/Private/McpTools.cpp"


class ToolDiscoveryTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        source = TOOLS_CPP.read_text()
        catalog, dispatch = source.split("FMcpToolResult FMcpTools::Call", 1)
        chunks = dict(re.findall(r'(ToolsJson\w+) = LR"json\((.*?)\)json"', catalog, re.S))
        names = ["Railroad", "Progression", "Route", "Factory", "Pipes", "Commerce", "Manual", "Foreman", "Blueprints", "Camera", "Architecture"]
        text = (
            chunks["ToolsJsonA"] + chunks["ToolsJsonA2"] + chunks["ToolsJsonB"].rstrip()[:-1]
            + "".join(chunks[f"ToolsJson{name}"] for name in names) + "]"
        )
        cls.catalog = json.loads(text)
        cls.tools = {tool["name"]: tool for tool in cls.catalog}
        cls.dispatch = set(re.findall(r'ToolName == TEXT\("([^"]+)"\)', dispatch))

    def test_tool_catalog_and_routes_match(self):
        self.assertEqual(len(self.catalog), len(self.tools))
        self.assertEqual(set(self.tools), self.dispatch)

    def test_cheat_tools_have_machine_readable_markers(self):
        for name in ("give_item", "spawn_buildable", "construct_test", "unlock_schematic",
                     "unlock_mam_tree", "set_phase", "initialize_starting_inventory"):
            with self.subTest(name=name):
                tool = self.tools[name]
                self.assertIs(tool["_meta"]["satisfactory-mcp/cheat"], True)
                self.assertTrue(tool["description"].startswith("[CHEAT]"))

    def test_cheat_arguments_match_schema_defaults(self):
        cases = (
            ("new_game", "skip_onboarding", True, True),
            ("wire", "charge_from", "none", "none"),
            ("submit_milestone", "from_player_inventory", False, True),
            ("submit_space_elevator", "from_player_inventory", False, True),
            ("claim_mam_research", "finish_now", True, False),
            ("build", "allow_synthetic_node_placement", True, False),
        )
        for tool_name, field, equals, default in cases:
            with self.subTest(tool=tool_name, field=field):
                tool = self.tools[tool_name]
                rule = tool["_meta"]["satisfactory-mcp/cheatArguments"][field]
                self.assertEqual(rule["equals"], equals)
                self.assertEqual(rule["default"], default)
                schema = tool["inputSchema"]["properties"][field]
                if "default" in schema:
                    self.assertEqual(schema["default"], default)

    def test_architecture_wallets_and_selection_are_discoverable(self):
        wallets = ["player", "storage", "depot", "worker"]
        customize = self.tools["customize_buildables"]["inputSchema"]
        self.assertEqual(customize["properties"]["charge_from"]["enum"], wallets)
        self.assertEqual([option["required"] for option in customize["oneOf"]], [
            ["x", "y", "z"], ["targets"], ["box"],
        ])
        self.assertEqual(customize["properties"]["pattern_rotation"]["enum"], [0, 90, 180, 270])
        dismantle = self.tools["dismantle_box"]["inputSchema"]
        self.assertEqual(dismantle["properties"]["refund_to"]["enum"], wallets)
        self.assertIs(dismantle["properties"]["apply"]["default"], False)
        self.assertIn("class_filter", dismantle["required"])
        build = self.tools["build"]["inputSchema"]["properties"]
        batch = self.tools["build_many"]["inputSchema"]["properties"]["items"]
        self.assertEqual(batch["maxItems"], 512)
        for field in ("exact", "pitch", "roll", "surface", "details"):
            self.assertEqual(build[field], batch["items"]["properties"][field])

    def test_capture_brightness_modes_are_discoverable(self):
        for tool, modes in (("screenshot", ["auto", "off"]), ("capture_view", ["auto", "off", "day"])):
            with self.subTest(tool=tool):
                field = self.tools[tool]["inputSchema"]["properties"]["brightness"]
                self.assertEqual(field["enum"], modes)
                self.assertEqual(field["default"], "auto")

    def test_worker_marker_icons_are_discoverable(self):
        names = ["person", "mining", "build", "logistics", "gather", "power", "scout"]
        for name in ("spawn_worker", "set_worker_status"):
            with self.subTest(name=name):
                tool = self.tools[name]
                self.assertEqual(tool["inputSchema"]["properties"]["icon"]["enum"], names)
                self.assertTrue(all(icon in tool["description"] for icon in names))
        status = self.tools["set_worker_status"]["inputSchema"]
        self.assertEqual(status["required"], ["worker"])
        self.assertEqual(status["anyOf"], [{"required": ["text"]}, {"required": ["icon"]}])

    def test_worker_tools_and_wallets_are_discoverable(self):
        for name, field in (
            ("build", "charge_from"), ("build_many", "charge_from"),
            ("build_belt", "charge_from"), ("build_pipe", "charge_from"),
            ("wire", "charge_from"), ("submit_milestone", "charge_from"),
            ("submit_space_elevator", "charge_from"), ("start_mam_research", "charge_from"),
            ("buy_sink_schematic", "charge_from"), ("gather", "charge_from"), ("dismantle", "refund_to"),
            ("blueprint_preview", "charge_from"), ("blueprint_place", "charge_from"),
        ):
            with self.subTest(name=name):
                properties = self.tools[name]["inputSchema"]["properties"]
                self.assertIn("worker", properties[field]["enum"])
                self.assertEqual(properties["worker"]["type"], "string")
        for name in ("spawn_worker", "list_workers", "worker_move", "set_worker_status", "despawn_worker"):
            with self.subTest(name=name):
                self.assertFalse(self.tools[name].get("_meta", {}).get("satisfactory-mcp/cheat", False))
        wire = self.tools["wire"]["_meta"]["satisfactory-mcp/cheatArguments"]["charge_from"]
        self.assertEqual(wire["defaultWhenPresent"], {"worker": "worker"})

    def test_worker_transfer_endpoint_does_not_require_coordinates(self):
        properties = self.tools["transfer_items"]["inputSchema"]["properties"]
        for direction in ("from", "to"):
            with self.subTest(direction=direction):
                endpoint = properties[direction]
                self.assertEqual(endpoint["required"], ["slot"])
                self.assertEqual(endpoint["if"]["properties"]["slot"]["const"], "worker")
                self.assertEqual(endpoint["then"]["required"], ["worker"])
                self.assertCountEqual(endpoint["else"]["required"], ["x", "y", "z"])

    def test_foreman_jobs_discoverable(self):
        jobs = self.tools["worker_queue"]["inputSchema"]["properties"]["jobs"]["items"]["oneOf"]
        self.assertEqual({job["properties"]["type"]["const"] for job in jobs},
                         {"move", "mine", "craft", "gather", "deposit", "withdraw", "refuel", "wait"})
        for name in ("worker_queue", "gather_area", "refuel_generators", "build_row", "factory_overview"):
            with self.subTest(name=name):
                self.assertFalse(self.tools[name].get("_meta", {}).get("satisfactory-mcp/cheat", False))
        until = self.tools["hand_mine"]["inputSchema"]["properties"]["until"]
        self.assertEqual({tuple(case["required"]) for case in until["oneOf"]}, {("count",), ("inventory",)})

    def test_worker_teleport_menu_tools_discoverable(self):
        tp = self.tools["teleport_player_to_worker"]
        self.assertFalse(tp.get("_meta", {}).get("satisfactory-mcp/cheat", False))
        self.assertEqual(tp["inputSchema"]["required"], ["name"])
        self.assertEqual(tp["inputSchema"]["properties"]["name"]["type"], "string")
        menu = self.tools["open_worker_menu"]
        self.assertFalse(menu.get("_meta", {}).get("satisfactory-mcp/cheat", False))
        self.assertEqual(menu["inputSchema"]["properties"]["open"]["type"], "boolean")
        self.assertEqual(menu["inputSchema"]["properties"]["open"]["default"], True)


    def test_logistics_tools_discoverable(self):
        for name in ("get_belt_status", "configure_smart_splitter", "configure_drone_port"):
            with self.subTest(name=name):
                self.assertFalse(self.tools[name].get("_meta", {}).get("satisfactory-mcp/cheat", False))
        status = self.tools["get_belt_status"]["inputSchema"]
        self.assertEqual(status["properties"]["points"]["maxItems"], 8)
        self.assertNotIn("build_belt_route", self.tools)
        belt = self.tools["build_belt"]["inputSchema"]
        self.assertIs(belt["properties"]["allow_loose_end"]["default"], False)
        self.assertEqual(belt["properties"]["lift_height_m"]["type"], "number")
        self.assertNotIn("lift_height_m", belt["required"])
        ground = self.tools["get_ground_z"]["inputSchema"]
        self.assertEqual(ground["properties"]["points"]["maxItems"], 100)
        self.assertEqual({tuple(case["required"]) for case in ground["oneOf"]}, {("x", "y"), ("points",), ("grid",)})
        splitter = self.tools["configure_smart_splitter"]["inputSchema"]["properties"]["outputs"]
        self.assertEqual((splitter["minItems"], splitter["maxItems"]), (3, 3))

    def test_machine_wallets_and_shop_bundles(self):
        machine = self.tools["transfer_machine_item"]["inputSchema"]["properties"]
        self.assertEqual(machine["charge_from"]["enum"], ["player", "storage", "worker"])
        self.assertIn("potential", machine["slot"]["enum"])
        source = self.tools["transfer_items"]["inputSchema"]["properties"]["from"]["properties"]["slot"]["enum"]
        self.assertIn("shop", source)
        destination = self.tools["transfer_items"]["inputSchema"]["properties"]["to"]["properties"]["slot"]["enum"]
        self.assertNotIn("shop", destination)

    def test_blueprint_tools_discoverable_and_paid(self):
        for name in ("blueprint_capture", "blueprint_list", "blueprint_get", "blueprint_preview", "blueprint_place"):
            with self.subTest(name=name):
                self.assertIn(name, self.tools)
                self.assertFalse(self.tools[name].get("_meta", {}).get("satisfactory-mcp/cheat", False))
        for name in ("blueprint_preview", "blueprint_place"):
            with self.subTest(name=name):
                schema = self.tools[name]["inputSchema"]
                props = schema["properties"]
                self.assertEqual(props["charge_from"]["enum"], ["player", "storage", "depot", "worker"])
                self.assertNotIn("none", props["charge_from"]["enum"])
                self.assertEqual(props["charge_from"]["default"], "player")
                self.assertEqual(props["repeat"]["properties"]["count"]["maximum"], 32)
                self.assertEqual({tuple(c["required"]) for c in schema["oneOf"]}, {("name",), ("blueprint",)})
        cap = self.tools["blueprint_capture"]["inputSchema"]
        self.assertEqual(cap["required"], ["name"])
        self.assertEqual(cap["properties"]["radius_m"]["maximum"], 200)
        self.assertEqual(cap["properties"]["ids"]["maxItems"], 512)

    def test_hard_drive_and_creature_hostility_and_transition_tools(self):
        for name in ("list_hard_drives", "claim_hard_drive", "rescan_hard_drive", "creature_hostility"):
            with self.subTest(name=name):
                self.assertIn(name, self.tools)
                self.assertFalse(self.tools[name].get("_meta", {}).get("satisfactory-mcp/cheat", False))
        claim = self.tools["claim_hard_drive"]["inputSchema"]
        self.assertEqual(claim["required"], ["schematic"])
        rescan = self.tools["rescan_hard_drive"]["inputSchema"]
        self.assertEqual(rescan["anyOf"], [{"required": ["hard_drive_id"]}, {"required": ["index"]}])
        hostility_tool = self.tools["creature_hostility"]
        hostility = hostility_tool["inputSchema"]["properties"]["mode"]
        self.assertEqual(hostility["enum"], ["default", "passive", "retaliate"])
        self.assertIn("GameUserSettings", hostility_tool["description"])
        self.assertIn("restarts", hostility_tool["description"])
        self.assertIn("every save", hostility_tool["description"])
        new_game_props = self.tools["new_game"]["inputSchema"]["properties"]
        self.assertEqual(new_game_props["creature_hostility"]["enum"], ["default", "passive", "retaliate"])
        self.assertEqual(new_game_props["wait"]["default"], False)
        load_game_props = self.tools["load_game"]["inputSchema"]["properties"]
        self.assertEqual(load_game_props["wait"]["default"], False)
        buy_props = self.tools["buy_sink_schematic"]["inputSchema"]["properties"]
        self.assertEqual((buy_props["count"]["minimum"], buy_props["count"]["maximum"], buy_props["count"]["default"]), (1, 100, 1))
        self.assertIn("crash_debris", self.tools["gather"]["inputSchema"]["properties"]["kind"]["enum"])
        self.assertIn("crash_debris", self.tools["gather_area"]["inputSchema"]["properties"]["kinds"]["items"]["enum"])

    def test_power_check_and_overview_schemas(self):
        pw = self.tools["power_check"]
        self.assertFalse(pw.get("_meta", {}).get("satisfactory-mcp/cheat", False))
        schema = pw["inputSchema"]
        self.assertEqual(schema["required"], ["near_x", "near_y"])
        props = schema["properties"]
        self.assertEqual(props["limit"]["type"], "integer")
        self.assertEqual((props["limit"]["minimum"], props["limit"]["maximum"], props["limit"]["default"]),
                         (1, 200, 50))
        self.assertEqual(props["offset"]["type"], "integer")
        self.assertEqual((props["offset"]["minimum"], props["offset"]["default"]), (0, 0))
        for token in ("totalMatched", "returned", "truncated", "byType"):
            self.assertIn(token, pw["description"])
        ov = self.tools["factory_overview"]
        self.assertFalse(ov.get("_meta", {}).get("satisfactory-mcp/cheat", False))
        for token in ("powerStorage", "netChargeMW", "percentFull"):
            self.assertIn(token, ov["description"])


if __name__ == "__main__":
    unittest.main()
