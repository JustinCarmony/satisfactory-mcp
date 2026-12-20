import pathlib
import tempfile
import unittest
from unittest.mock import Mock, patch

import factory_first as campaign


class ContinuousCampaignTest(unittest.TestCase):
    def setUp(self):
        self.nodes = campaign.parse_capabilities(campaign.GRAPH)
        self.receipts = {
            name: {"session": campaign.SESSION}
            for name in (
                "landing", "site_survey", "starter_supply", "hub_and_logistics",
                "concrete_quarry", "copper_pavilion",
            )
        }

    def test_only_ready_implemented_steps_can_run(self):
        status = campaign.campaign_status(self.nodes, self.receipts, {}, False)
        self.assertEqual(status["next"], "stocktake")
        self.assertEqual(status["waitingFor"]["iron_viaduct_plates"], ["stocktake"])
        self.receipts["stocktake"] = {"session": campaign.SESSION}
        status = campaign.campaign_status(self.nodes, self.receipts, {}, False)
        self.assertEqual(status["next"], "iron_viaduct_plates")
        self.assertEqual(status["waitingFor"]["iron_viaduct_rods"], ["iron_viaduct_plates"])
        self.receipts["iron_viaduct_plates"] = {"session": campaign.SESSION}
        status = campaign.campaign_status(self.nodes, self.receipts, {}, False)
        self.assertEqual(status["next"], "iron_viaduct_rods")
        self.assertEqual(status["waitingFor"]["iron_viaduct"], ["iron_viaduct_rods"])
        self.receipts["iron_viaduct_rods"] = {"session": campaign.SESSION}
        status = campaign.campaign_status(self.nodes, self.receipts, {}, False)
        self.assertEqual(status["next"], "iron_viaduct")
        self.receipts["iron_viaduct"] = {"session": campaign.SESSION}
        status = campaign.campaign_status(self.nodes, self.receipts, {}, False)
        self.assertEqual(status["next"], "restart_plate_production")
        self.receipts["restart_plate_production"] = {"session": campaign.SESSION}
        self.assertEqual(campaign.campaign_status(self.nodes, self.receipts, {}, False)["next"],
                         "restart_cable_production")
        self.receipts["restart_cable_production"] = {"session": campaign.SESSION}
        status = campaign.campaign_status(self.nodes, self.receipts, {}, False)
        self.assertEqual(status["next"], "stockpile_viaduct_rods")
        self.receipts["stockpile_viaduct_rods"] = {"session": campaign.SESSION}
        status = campaign.campaign_status(self.nodes, self.receipts, {}, False)
        self.assertEqual(status["next"], "part_assembly")
        self.receipts["part_assembly"] = {"session": campaign.SESSION}
        status = campaign.campaign_status(self.nodes, self.receipts, {}, False)
        self.assertEqual(status["readyForImplementation"], ["smart_plating_courtyard"])

    def test_part_assembly_only_counts_retrievable_rods(self):
        node = next(node for node in self.nodes if node["id"] == "part_assembly")
        actor = {"at": campaign.point(0, 0, 0), "built": "Recorded actor"}
        run = Mock(log={
            "iron_viaduct_plates": {"buffer": actor},
            "iron_viaduct_rods": {"buffer": actor},
            "iron_viaduct": {"buffer": actor, "constructor": actor},
            "copper_pavilion": {"cableBuffer": actor},
        })
        costs = {"Iron Rod": 200, "Iron Plate": 300, "Screws": 500, "Cable": 200}
        counts = {"Iron Rod": 92, "Iron Plate": 300, "Screws": 500, "Cable": 200}
        hub = {"location": actor["at"], "tradingPostBuilt": True, "isShipAtTradingPost": True}
        milestone = {
            "class": campaign.PART_ASSEMBLY, "purchased": False, "paidOffCost": [],
            "remainingCost": [{"item": item, "count": count} for item, count in costs.items()],
        }
        replies = {
            "get_progression": {"hub": hub}, "list_schematics": {"schematics": [milestone]},
            "get_player_state": {"positionMeters": campaign.point(100, 0, 0)},
        }
        run.client.call.side_effect = lambda tool, *args: replies[tool]
        screw = {"isPaused": False, "recipe": "Recipe_Screw_C",
                 "inputInventory": [{"item": "Iron Rod", "count": 108}]}
        with (tempfile.TemporaryDirectory() as directory,
              patch.object(campaign, "inv_counts", return_value={}),
              patch.object(campaign, "storage_count", side_effect=lambda run, actor, item: counts[item]),
              patch.object(campaign, "machine_status_at", return_value=screw)):
            attempt_file = pathlib.Path(directory) / "attempt.json"
            with self.assertRaisesRegex(campaign.McpError, "92 of 200 Iron Rod"):
                campaign.run_step(run, node, attempt_file)
            self.assertFalse(attempt_file.exists())
            run.mutate.assert_not_called()
            run.save.assert_not_called()
            screw["isPaused"] = True
            planned_costs, withdrawals = campaign.part_assembly_plan(run)
            self.assertEqual(planned_costs, costs)
            self.assertEqual(withdrawals[:2], [(actor, "Iron Rod", 108, "input"),
                                              (actor, "Iron Rod", 92, "storage")])

    def test_stockpile_shortage_does_not_start_an_attempt(self):
        node = next(node for node in self.nodes if node["id"] == "stockpile_viaduct_rods")
        run = Mock(log={"iron_viaduct": {"constructor": {}, "buffer": {}},
                        "iron_viaduct_rods": {"constructor": {}}})
        run.client.call.return_value = {"positionMeters": campaign.point(0, 0, 0)}
        with (tempfile.TemporaryDirectory() as directory,
              patch.object(campaign, "storage_count", return_value=499)):
            attempt_file = pathlib.Path(directory) / "attempt.json"
            with self.assertRaisesRegex(campaign.McpError, "499 of 500"):
                campaign.run_step(run, node, attempt_file)
            self.assertFalse(attempt_file.exists())
        run.save.assert_not_called()
        run.mutate.assert_not_called()

    def test_unpowered_rod_stockpile_checks_reserve_before_attempt(self):
        rods = {"constructor": {"at": {"x": 1}, "built": "Constructor"},
                "burner": {"at": {"x": 2}, "built": "Burner"}}
        screw = {"at": {"x": 3}, "built": "Constructor"}
        run = Mock(log={"iron_viaduct_rods": rods,
                        "iron_viaduct": {"constructor": screw, "buffer": {}},
                        "starter_supply": {"fuelContainers": [{}]}})
        run.client.call.return_value = {"positionMeters": campaign.point(0, 0, 0)}
        status = {"connections": [{"connected": True}], "hasPower": False, "isPaused": False}
        readbacks = [{**status, "recipe": "Recipe_IronRod_C"},
                     {**status, "recipe": "Recipe_Screw_C"}, {}]
        with (patch.object(campaign, "storage_count", side_effect=[516, 79]),
              patch.object(campaign, "machine_status_at", side_effect=readbacks)):
            with self.assertRaisesRegex(campaign.McpError, "79 of 80 Biomass"):
                campaign.rod_stockpile_preflight(run)
        with (patch.object(campaign, "storage_count", side_effect=[516, 80]),
              patch.object(campaign, "machine_status_at", side_effect=readbacks)):
            self.assertEqual(campaign.rod_stockpile_preflight(run), (516, False, True))
        run.mutate.assert_not_called()

    def test_stop_on_pause_or_missing_opening_receipts(self):
        self.assertIsNone(campaign.campaign_status(self.nodes, self.receipts, {}, True)["next"])
        self.receipts.pop("starter_supply")
        status = campaign.campaign_status(self.nodes, self.receipts, {}, False)
        self.assertEqual(status["openingReceiptsMissing"], ["starter_supply"])
        self.assertIsNone(status["next"])

    def test_attempt_does_not_replay_from_an_old_journal(self):
        node = next(node for node in self.nodes if node["id"] == "stocktake")
        run = Mock(world_id=7)
        run.stocktake.side_effect = campaign.McpError("native delivery stopped")
        with tempfile.TemporaryDirectory() as directory:
            attempt_file = pathlib.Path(directory) / "attempt.json"
            with self.assertRaisesRegex(campaign.McpError, "native delivery stopped"):
                campaign.run_step(run, node, attempt_file)
            attempt = campaign.read_json(attempt_file)
            run.save.assert_called_once_with(attempt["recoverySave"])
            run.record.assert_not_called()
        status = campaign.campaign_status(self.nodes, self.receipts, attempt, False)
        self.assertEqual(status["interruption"], attempt)
        self.assertIsNone(status["next"])
        self.receipts["stocktake"] = {"session": campaign.SESSION, "attemptId": attempt["id"]}
        status = campaign.campaign_status(self.nodes, self.receipts, attempt, False)
        self.assertIsNone(status["interruption"])
        self.assertEqual(status["next"], "iron_viaduct_plates")

    @patch.object(campaign, "McpClient")
    def test_wrong_world_is_rejected(self, client_class):
        client = client_class.return_value
        client.call.return_value = {"sessionName": "AI v1", "worldId": 3, "hasPawn": True}
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaisesRegex(campaign.McpError, "Load the playable MCP Factory First"):
                campaign.FactoryRun(pathlib.Path(directory), unattended=True)
        client.call.assert_called_once_with("get_game_info")

    @patch.object(campaign, "McpClient")
    def test_player_turn_blocks_mutation(self, client_class):
        client_class.return_value.call.return_value = {
            "sessionName": campaign.SESSION, "worldId": 3, "hasPawn": True,
        }
        pose = ({"x": 1, "y": 2, "z": 3}, 90)
        with (tempfile.TemporaryDirectory() as directory,
              patch.object(campaign, "STATE_DIR", pathlib.Path(directory)),
              patch.object(campaign.time, "sleep"),
              patch.object(campaign.FactoryRun, "idle_pose", side_effect=[pose, pose, (pose[0], 92)])):
            run = campaign.FactoryRun(pathlib.Path(directory), unattended=True)
            with self.assertRaisesRegex(campaign.McpError, "moved or turned"):
                run.mutate("build", {})
        self.assertTrue(all(call.args[0] == "get_game_info" for call in run.client.call.call_args_list))


class PavilionWireBootstrapTest(unittest.TestCase):
    """The Iron Viaduct borrows Wire from the Copper Pavilion without stranding its Cable wing."""

    BUFFER = {"at": {"x": -332.0, "y": 2371.0, "z": -17.0}, "built": "Build_StorageContainerMk1_C"}

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.state = pathlib.Path(directory.name)
        for patcher in (
            patch.object(campaign, "STATE_DIR", self.state),
            patch.object(campaign.time, "sleep"),
        ):
            patcher.start()
            self.addCleanup(patcher.stop)
        self.calls = []
        self.run = Mock(log={
            "copper_pavilion": {"wireBuffer": self.BUFFER},
            "starter_supply": {"fuelContainers": [{"at": {"x": -800.0, "y": 2179.0, "z": 0.0}}]},
        }, attempt={"id": "abc"})
        self.run.mutate.side_effect = self.mutate

    def mutate(self, tool, args):
        self.calls.append((tool, {key: args[key] for key in ("standby", "slot", "count") if key in args}))
        if tool == "configure_machine":
            return {"standby": args["standby"]}
        if tool == "reset_power_fuse":
            return {"isTripped": False}
        machine = self.BUFFER["built"] if args.get("slot") == "storage" and args.get("to_machine") is False \
            and args["x"] == self.BUFFER["at"]["x"] else "Build_GeneratorBiomass_Automated_C"
        return {"moved": args["count"], "machine": machine}

    def status(self, paused):
        cabler = {"recipe": "Recipe_Cable_C", "isPaused": paused, "inputInventory": [{"item": "Wire", "count": 2}]}
        return lambda client, at, built: cabler if built == "Build_ConstructorMk1_C" else {}

    def supply(self, paused, buffered):
        with (patch.object(campaign, "machine_status_at", side_effect=self.status(paused)),
              patch.object(campaign, "storage_count", side_effect=buffered)):
            return campaign.supply_viaduct_wire(self.run, 3)

    def test_standby_collects_wire_in_the_buffer_then_restarts_cable(self):
        fuel = self.supply(False, [0, 0, 1, 3])
        self.assertEqual(fuel, campaign.PAVILION_BOOTSTRAP_FUEL)
        self.assertEqual(self.calls, [
            ("configure_machine", {"standby": True}),
            ("transfer_machine_item", {"slot": "storage", "count": 12}),
            ("transfer_machine_item", {"slot": "fuel", "count": 12}),
            ("reset_power_fuse", {}),
            ("transfer_machine_item", {"slot": "storage", "count": 3}),
            ("configure_machine", {"standby": False}),
        ])
        self.assertFalse(campaign.pavilion_standby_marker().exists())

    def test_marker_is_written_before_standby_and_survives_a_takeover(self):
        def takeover():
            self.assertEqual(campaign.read_json(campaign.pavilion_standby_marker())["attemptId"], "abc")
            raise campaign.McpError("The player moved or turned during the run")
        self.run.check_takeover.side_effect = takeover
        with self.assertRaisesRegex(campaign.McpError, "moved or turned"):
            self.supply(False, [0, 0, 1])
        self.assertNotIn(("configure_machine", {"standby": False}), self.calls)
        self.assertTrue(campaign.pavilion_standby_marker().exists())

    def test_resumed_run_takes_buffered_wire_and_restores_owned_standby(self):
        campaign.write_json(campaign.pavilion_standby_marker(), {"attemptId": "old"})
        fuel = self.supply(True, [88])
        self.assertEqual(fuel, 0)
        self.assertEqual(self.calls, [
            ("transfer_machine_item", {"slot": "storage", "count": 3}),
            ("configure_machine", {"standby": False}),
        ])
        self.assertFalse(campaign.pavilion_standby_marker().exists())

    def test_unowned_standby_stops_before_any_change(self):
        with self.assertRaisesRegex(campaign.McpError, "without a Factory First marker"):
            self.supply(True, [88])
        self.assertEqual(self.calls, [])

    def test_running_cable_wing_with_enough_buffered_wire_is_left_running(self):
        self.assertEqual(self.supply(False, [5]), 0)
        self.assertEqual(self.calls, [("transfer_machine_item", {"slot": "storage", "count": 3})])

    def test_slow_delivery_times_out_and_keeps_the_marker(self):
        with patch.object(campaign.time, "monotonic", side_effect=[0, 0, campaign.WIRE_BOOTSTRAP_TIMEOUT]):
            with self.assertRaisesRegex(campaign.McpError, "buffered 1 of 3"):
                self.supply(False, [0, 1, 1])
        self.assertTrue(campaign.pavilion_standby_marker().exists())


class AttemptMutationLogTest(unittest.TestCase):
    @patch.object(campaign, "McpClient")
    def test_held_attempt_lists_each_requested_change(self, client_class):
        client_class.return_value.call.return_value = {
            "sessionName": campaign.SESSION, "worldId": 3, "hasPawn": True, "standby": True,
        }
        with tempfile.TemporaryDirectory() as directory:
            run = campaign.FactoryRun(pathlib.Path(directory))
            attempt_file = pathlib.Path(directory) / "attempt.json"
            run.attempt, run.attempt_file = {"id": "abc", "node": "iron_viaduct_plates"}, attempt_file
            run.mutate("configure_machine", {"x": 1, "standby": True})
            self.assertEqual(campaign.read_json(attempt_file)["mutations"], [
                {"tool": "configure_machine", "args": {"x": 1, "standby": True}},
            ])
