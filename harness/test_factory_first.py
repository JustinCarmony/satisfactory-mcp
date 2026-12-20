from contextlib import nullcontext
import pathlib
import tempfile
import unittest
from unittest.mock import Mock, patch

import factory_first as campaign


class CampaignBurnerRefillTest(unittest.TestCase):
    def test_returns_biomass_that_does_not_fit_in_the_native_slot(self):
        burner = campaign.PAVILION_BURNER
        cache = {"at": campaign.point(0, 0, 0), "built": "Build_StorageContainerMk1_C"}
        run = Mock()
        run.mutate.side_effect = [
            {"machine": cache["built"], "moved": 200, "playerCount": 205},
            {"machine": burner["built"], "moved": 162, "playerCount": 43},
            {"machine": cache["built"], "moved": 38, "playerCount": 5},
        ]

        self.assertEqual(campaign.refill_campaign_burner(run, burner, cache, 500), 162)
        withdraw, fill, refund = [call.args[1] for call in run.mutate.call_args_list]
        self.assertEqual(withdraw["count"], 200)
        self.assertFalse(withdraw["to_machine"])
        self.assertEqual(fill["slot"], "fuel")
        self.assertEqual(refund["count"], 38)
        self.assertEqual(refund["slot"], "storage")

    def test_repeat_refill_leaves_a_powered_circuit_and_player_fuel_alone(self):
        burner = campaign.PAVILION_BURNER
        machine = campaign.PAVILION_CABLER
        cache = {"at": campaign.point(0, 0, 0), "built": "Build_StorageContainerMk1_C"}
        status = {"hasPower": True, "isProducing": True, "isPaused": False}
        circuits = [("Cable", burner, campaign.PAVILION_FUSE, machine, cache, "Recipe_Cable_C")]
        plan = circuits, [cache], [500], {"Cable": status}
        run = Mock()
        run.work_unit.return_value = nullcontext()
        with (patch.object(campaign, "refill_campaign_burner", return_value=17),
              patch.object(campaign, "storage_count", side_effect=[50, 53, 483]),
              patch.object(campaign, "machine_status_at", return_value=status),
              patch.object(campaign, "inv_counts", return_value={campaign.FUEL: 5})):
            receipt = campaign.restore_courtyard_supply(run, plan, checkpoint="refill_test", repeat=True)
        run.mutate.assert_not_called()
        run.save.assert_called_once_with("factory_first_refill_test")
        self.assertEqual(receipt["reserveAfter"], [483])
        self.assertEqual(receipt["circuits"]["Cable"]["bufferAfter"], 53)


class CourtyardBatchClearanceTest(unittest.TestCase):
    def test_plate_feed_checks_the_hopper_without_reserving_the_entire_courtyard(self):
        run = Mock()
        hopper = {"at": campaign.point(-564, 2372, -37)}
        assembler = {"at": campaign.point(-562, 2387, -37), "built": "Build_AssemblerMk1_C"}
        output = {"at": campaign.point(-562, 2401, -37)}
        run.log = {"courtyard_reinforced_plates": {"hopper": hopper, "assembler": assembler, "buffer": output}}
        run.client.call.return_value = {"positionMeters": campaign.point(-543.56, 2370.57, -38.3)}
        sources = {"Iron Plate": {"at": campaign.point(-548, 2330, -37)},
                   "Screws": {"at": campaign.point(-508, 2375, -37)}}
        status = {"recipe": campaign.COURTYARD_RECIPE, "isPaused": False, "hasPower": True,
                  "isProducing": False, "inputInventory": [], "outputInventory": []}
        with (patch.object(campaign, "storage_count", side_effect=[1, 42, 84, 0, 0]),
              patch.object(campaign, "machine_status_at", return_value=status),
              patch.object(campaign, "courtyard_buffers", return_value=sources)):
            plan = campaign.courtyard_plate_batch_plan(run)
        self.assertEqual(plan[2], {"Iron Plate": 42, "Screws": 84})

        run.client.call.return_value = {"positionMeters": hopper["at"]}
        with self.assertRaisesRegex(campaign.McpError, "near a Courtyard batch target"):
            campaign.courtyard_plate_batch_plan(run)


class CampaignDispatchTest(unittest.TestCase):
    def test_courtyard_supply_and_plate_batch_dispatch_without_factory_run_methods(self):
        for name, preflight in (
            ("restore_courtyard_supply", "courtyard_supply_plan"),
            ("bootstrap_courtyard_plates", "courtyard_plate_batch_plan"),
            ("bootstrap_courtyard_rotors", "courtyard_rotor_batch_plan"),
        ):
            with self.subTest(name=name):
                run = Mock(spec=campaign.FactoryRun)
                node = {"id": name, "status": "implemented", "scenario": name}
                with patch.object(campaign, preflight) as prepare, patch.object(campaign, name) as execute:
                    campaign.run_step(run, node)
                prepare.assert_called_once_with(run)
                execute.assert_called_once_with(run, prepare.return_value)
                run.record.assert_called_once_with(name, execute.return_value)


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
        self.assertEqual(status["next"], "start_courtyard_wire")
        self.receipts["start_courtyard_wire"] = {"session": campaign.SESSION}
        status = campaign.campaign_status(self.nodes, self.receipts, {}, False)
        self.assertEqual(status["next"], "courtyard_reinforced_plates")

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


class ActorScopedCampaignTest(unittest.TestCase):
    def test_movement_between_refill_legs_does_not_interrupt_or_admit_the_next_circuit(self):
        cache = {"at": campaign.point(0, 0, 0), "built": "Build_StorageContainerMk1_C"}
        burner = campaign.PAVILION_BURNER
        player = {"positionMeters": campaign.point(1000, 1000, 0), "yawDegrees": 0}

        def call(tool, args=None):
            if tool == "get_game_info":
                return {"worldId": 3, "sessionName": campaign.SESSION, "hasPawn": True}
            if tool == "get_player_state":
                return player
            if args.get("to_machine") is False:
                # Justin passes the burner and turns while the Biomass is in transit.
                player.update(positionMeters=burner["at"], yawDegrees=90)
                return {"machine": cache["built"], "moved": 200, "playerCount": 205}
            return {"machine": burner["built"], "moved": 200, "playerCount": 5}

        with (tempfile.TemporaryDirectory() as directory,
              patch.object(campaign, "STATE_DIR", pathlib.Path(directory)),
              patch.object(campaign, "McpClient") as client,
              patch.object(campaign.FactoryRun, "idle_pose") as pose):
            client.return_value.call.side_effect = call
            run = campaign.FactoryRun(pathlib.Path(directory), unattended=True, actor_scoped=True)
            with run.work_unit((cache["at"], burner["at"])):
                self.assertEqual(campaign.refill_campaign_burner(run, burner, cache, 200), 200)
            with self.assertRaises(campaign.PlayerAreaBusy), run.work_unit((burner["at"],)):
                self.fail("A new refill started next to the player")
            pose.assert_not_called()
        self.assertEqual(sum(c.args[0] == "transfer_machine_item" for c in run.client.call.call_args_list), 2)

    def test_player_arrival_after_checkpoint_yields_without_an_interruption(self):
        def save(tool, args=None):
            if tool == "get_game_info":
                return {"worldId": 3, "sessionName": campaign.SESSION, "hasPawn": True}
            return {"ok": True, "sessionName": campaign.SESSION}

        with (tempfile.TemporaryDirectory() as directory,
              patch.object(campaign, "STATE_DIR", pathlib.Path(directory)),
              patch.object(campaign, "McpClient") as client,
              patch.object(campaign, "courtyard_plate_batch_plan"),
              patch.object(campaign, "bootstrap_courtyard_plates", side_effect=campaign.PlayerAreaBusy("Busy"))):
            client.return_value.call.side_effect = save
            run = campaign.FactoryRun(pathlib.Path(directory), unattended=True, actor_scoped=True)
            node = {"id": "bootstrap_courtyard_plates", "scenario": "bootstrap_courtyard_plates",
                    "status": "implemented"}
            attempt = pathlib.Path(directory) / "attempt.json"
            with self.assertRaises(campaign.PlayerAreaBusy):
                campaign.run_step(run, node, attempt)
            self.assertFalse(attempt.exists())
            self.assertFalse((pathlib.Path(directory) / "game-receipts.json").exists())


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
                {"tool": "configure_machine", "args": {"x": 1, "standby": True},
                 "result": client_class.return_value.call.return_value},
            ])


def actor(x, built="Build_StorageContainerMk1_C"):
    return {"at": campaign.point(x, 0.0, -36.5), "built": built}


PART_ASSEMBLY_COST = {"Cable": 200, "Iron Rod": 200, "Screws": 500, "Iron Plate": 300}
PART_ASSEMBLY_LOG = {
    "iron_viaduct_plates": {"buffer": actor(1.0)},
    "iron_viaduct_rods": {"buffer": actor(2.0)},
    "iron_viaduct": {"buffer": actor(3.0), "constructor": actor(4.0, "Build_ConstructorMk1_C")},
    "copper_pavilion": {"cableBuffer": actor(5.0)},
}


def cost_rows(costs):
    return [{"item": item, "count": count} for item, count in costs.items()]


class PartAssemblyLaunchTest(unittest.TestCase):
    """A launched milestone reports its full native cost as remaining; that is not a failed payment."""

    def run_payment(self, paid, after):
        run = campaign.FactoryRun.__new__(campaign.FactoryRun)
        run.log = PART_ASSEMBLY_LOG
        run.mutate = Mock(side_effect=lambda tool, args: (
            {"isActive": True} if tool == "select_milestone" else paid))
        run.viewport = Mock(return_value="screenshots/part_assembly.jpg")
        run.save = Mock(return_value="factory_first_part_assembly")
        run.client = Mock()
        with (patch.object(campaign, "part_assembly_plan", return_value=(PART_ASSEMBLY_COST, [])),
              patch.object(campaign, "inv_counts", side_effect=[dict(PART_ASSEMBLY_COST), after]),
              patch.object(campaign, "part_assembly_schematic", return_value={"purchased": True})):
            return run, run.part_assembly()

    @staticmethod
    def launched(_self=None, **changes):
        return {
            "ok": True, "class": campaign.PART_ASSEMBLY, "fromPlayerInventory": True, "isPaidOff": True,
            "purchased": True, "launched": True, "shipAtTradingPost": False, "timeUntilShipReturn": 360.0,
            "refundedItems": 0, "remainingCost": cost_rows(PART_ASSEMBLY_COST), **changes,
        }

    def test_full_post_launch_remaining_cost_passes_with_exact_debits(self):
        run, outcome = self.run_payment(self.launched(), {})
        self.assertEqual(outcome["costs"], PART_ASSEMBLY_COST)
        self.assertEqual(outcome["freighterReturnSeconds"], 360.0)
        run.save.assert_called_once_with("factory_first_part_assembly")

    def test_refunds_or_a_docked_freighter_fail(self):
        for changes in ({"refundedItems": 5}, {"shipAtTradingPost": True}, {"launched": False}):
            with self.subTest(changes=changes), self.assertRaisesRegex(campaign.McpError, "did not complete"):
                self.run_payment(self.launched(**changes), {})

    def test_inexact_debit_fails(self):
        with self.assertRaisesRegex(campaign.McpError, "debits did not match"):
            self.run_payment(self.launched(), {"Screws": 1})


class PartAssemblyReconcileTest(unittest.TestCase):
    """A held Part Assembly attempt that already launched is reconciled forward, never paid again."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.attempt_file = pathlib.Path(directory.name) / "attempt.json"
        log = PART_ASSEMBLY_LOG

        def take(source, item, count, slot="storage"):
            return {"tool": "transfer_machine_item", "args": {
                **source["at"], "radius_m": 1, "slot": slot, "item": item, "count": count, "to_machine": False,
            }}
        self.attempt = {
            "id": "ef796c1a00000000", "node": "part_assembly", "worldId": 3,
            "recoverySave": "factory_first_before_part_assembly_ef796c1a",
            "mutations": [
                {"tool": "save_game", "args": {"name": "factory_first_before_part_assembly_ef796c1a"}},
                take(log["copper_pavilion"]["cableBuffer"], "Cable", 138),
                take(log["iron_viaduct"]["constructor"], "Iron Rod", 94, "input"),
                take(log["iron_viaduct_rods"]["buffer"], "Iron Rod", 106),
                take(log["iron_viaduct"]["buffer"], "Screws", 500),
                take(log["iron_viaduct_plates"]["buffer"], "Iron Plate", 298),
                {"tool": "select_milestone", "args": {"schematic": campaign.PART_ASSEMBLY}},
                {"tool": "submit_milestone", "args": {
                    "schematic": campaign.PART_ASSEMBLY, "from_player_inventory": True, "launch": True}},
            ],
        }
        campaign.write_json(self.attempt_file, self.attempt)
        self.milestone = {
            "class": campaign.PART_ASSEMBLY, "purchased": True, "isPaidOff": False,
            "cost": cost_rows(PART_ASSEMBLY_COST), "remainingCost": cost_rows(PART_ASSEMBLY_COST),
            "paidOffCost": [],
        }
        self.hub = {"activeSchematic": None, "isShipAtTradingPost": False}
        self.inventory = {"Wire": 12}
        self.run = Mock(log=log, world_id=3)
        self.run.viewport.return_value = "screenshots/part_assembly.jpg"
        self.run.save.return_value = "factory_first_part_assembly"
        replies = {
            "list_schematics": lambda: {"schematics": [self.milestone]},
            "get_progression": lambda: {"hub": self.hub},
        }
        self.run.client.call.side_effect = lambda tool, *args: replies[tool]()

    def reconcile(self, **options):
        with patch.object(campaign, "inv_counts", side_effect=lambda client: self.inventory):
            return campaign.reconcile_attempt(self.run, self.attempt, self.attempt_file, **options)

    def assert_refused(self, message):
        with self.assertRaisesRegex(campaign.McpError, message):
            self.reconcile()
        self.assertTrue(self.attempt_file.exists())
        self.run.save.assert_not_called()
        self.run.record.assert_not_called()
        self.run.mutate.assert_not_called()

    def test_launched_payment_is_recorded_without_paying_again(self):
        outcome = self.reconcile()
        self.assertEqual(outcome["costs"], PART_ASSEMBLY_COST)
        self.assertEqual(outcome["withdrawals"], {
            "storage": {"Cable": 138, "Iron Rod": 106, "Screws": 500, "Iron Plate": 298},
            "screwConstructorInput": {"Iron Rod": 94},
        })
        self.assertTrue(outcome["reconciled"])
        self.assertEqual(outcome["attemptId"], self.attempt["id"])
        self.run.save.assert_called_once_with("factory_first_part_assembly")
        self.run.record.assert_called_once_with("part_assembly", outcome)
        self.run.mutate.assert_not_called()
        self.assertEqual(self.run.attempt_file, self.attempt_file)
        self.assertFalse(self.attempt_file.exists())
        nodes = campaign.parse_capabilities(campaign.GRAPH)
        receipts = {node["id"]: {"session": campaign.SESSION} for node in nodes if node["id"] != "part_assembly"}
        receipts["part_assembly"] = {"session": campaign.SESSION, "attemptId": outcome["attemptId"]}
        self.assertIsNone(campaign.campaign_status(nodes, receipts, self.attempt, False)["interruption"])

    def test_check_only_changes_nothing(self):
        held = self.attempt_file.read_bytes()
        evidence = self.reconcile(check_only=True)
        self.assertEqual(evidence["reconciledFrom"], self.attempt["id"])
        self.run.viewport.assert_not_called()
        self.run.save.assert_not_called()
        self.run.record.assert_not_called()
        self.assertEqual(self.attempt_file.read_bytes(), held)

    def test_stored_native_replies_are_checked_and_carried(self):
        for row in self.attempt["mutations"][1:-2]:
            source = next(actor for actor in (
                PART_ASSEMBLY_LOG["copper_pavilion"]["cableBuffer"], PART_ASSEMBLY_LOG["iron_viaduct"]["constructor"],
                PART_ASSEMBLY_LOG["iron_viaduct_rods"]["buffer"], PART_ASSEMBLY_LOG["iron_viaduct"]["buffer"],
                PART_ASSEMBLY_LOG["iron_viaduct_plates"]["buffer"],
            ) if actor["at"]["x"] == row["args"]["x"])
            row["result"] = {"moved": row["args"]["count"], "machine": source["built"]}
        submit = self.attempt["mutations"][-1]
        submit["result"] = PartAssemblyLaunchTest.launched(None)
        self.assertEqual(self.reconcile(check_only=True)["freighterReturnSeconds"], 360.0)
        submit["result"] = PartAssemblyLaunchTest.launched(None, refundedItems=4)
        self.assert_refused("does not show a launched payment")
        submit["result"] = PartAssemblyLaunchTest.launched(None)
        self.attempt["mutations"][1]["result"]["moved"] = 1
        self.assert_refused("did not move what it requested")

    def test_failed_receipt_save_can_be_retried(self):
        run = campaign.FactoryRun.__new__(campaign.FactoryRun)
        run.log, run.world_id, run.unattended, run.player_pose = PART_ASSEMBLY_LOG, 3, False, None
        run.attempt, run.attempt_file = {}, None
        run.viewport = Mock(return_value="screenshots/part_assembly.jpg")
        run.record = Mock()
        saves = [campaign.McpError("save failed"), {"ok": True, "sessionName": campaign.SESSION}]

        def call(tool, *args, **kwargs):
            if tool == "get_game_info":
                return {"sessionName": campaign.SESSION, "hasPawn": True, "worldId": 3}
            if tool == "save_game":
                reply = saves.pop(0)
                if isinstance(reply, Exception):
                    raise reply
                return reply
            return {"list_schematics": {"schematics": [self.milestone]}, "get_progression": {"hub": self.hub}}[tool]
        run.client = Mock()
        run.client.call.side_effect = call
        with patch.object(campaign, "inv_counts", return_value={}):
            with self.assertRaisesRegex(campaign.McpError, "save failed"):
                campaign.reconcile_attempt(run, self.attempt, self.attempt_file)
            held = campaign.read_json(self.attempt_file)
            self.assertEqual(held["mutations"][-1]["tool"], "save_game")
            outcome = campaign.reconcile_attempt(run, held, self.attempt_file)
        self.assertEqual(outcome["save"], "factory_first_part_assembly")
        run.record.assert_called_once()
        self.assertFalse(self.attempt_file.exists())
        self.assertFalse(any(call.args[0] in {"submit_milestone", "select_milestone", "transfer_machine_item"}
                             for call in run.client.call.call_args_list))

    def test_duplicate_sources_are_summed(self):
        mutations = self.attempt["mutations"]
        mutations[5]["args"]["count"] = 100
        mutations.insert(6, campaign.json.loads(campaign.json.dumps(mutations[5])))
        self.inventory = {}
        self.assertEqual(self.reconcile(check_only=True)["withdrawals"]["storage"]["Iron Plate"], 200)

    def test_malformed_hold_is_a_clean_refusal(self):
        del self.attempt["recoverySave"]
        self.assert_refused("incomplete")

    def test_check_only_requires_reconcile(self):
        with (patch.object(campaign.sys, "argv", ["factory_first.py", "--journal-dir", "x", "--status", "--check-only"]),
              patch("sys.stderr"), self.assertRaises(SystemExit)):
            campaign.main()

    def test_unpurchased_milestone_points_to_the_recovery_save(self):
        self.milestone["purchased"] = False
        self.assert_refused("restore the recovery save")

    def test_materials_back_in_inventory_leave_the_debit_unproven(self):
        self.inventory = {"Screws": 3}
        self.assert_refused("exact debit is unproven")

    def test_selected_milestone_is_refused(self):
        self.hub["activeSchematic"] = {"class": campaign.PART_ASSEMBLY}
        self.assert_refused("still has Part Assembly selected")

    def test_other_world_is_refused(self):
        self.run.world_id = 4
        self.assert_refused("world 4 is loaded")

    def test_unexpected_mutation_logs_are_refused(self):
        cases = {
            "grant": lambda m: m.insert(1, {"tool": "give_item", "args": {"item": "Screws", "count": 500}}),
            "no submit": lambda m: m.pop(),
            "no launch": lambda m: m[-1]["args"].update(launch=False),
            "foreign source": lambda m: m[1]["args"].update(x=99.0),
            "deposit": lambda m: m[2]["args"].update(to_machine=True),
            "after submit": lambda m: m.append({"tool": "build", "args": {}}),
            "wrong select": lambda m: m[-2]["args"].update(schematic="Schematic_2-2_C"),
        }
        original = campaign.json.loads(campaign.json.dumps(self.attempt))
        for label, change in cases.items():
            with self.subTest(label):
                self.attempt = campaign.json.loads(campaign.json.dumps(original))
                change(self.attempt["mutations"])
                self.assert_refused("not a Part Assembly payment|outside the recorded factory buffers")

    def test_over_withdrawal_is_refused(self):
        self.attempt["mutations"][4]["args"]["count"] = 501
        self.assert_refused("do not fit the native Part Assembly cost")

    def test_unreconcilable_nodes_are_refused(self):
        self.attempt["node"] = "stocktake"
        self.assert_refused("no forward reconciliation")


def courtyard_actor(x, y, z=-36.5, built="Build_StorageContainerMk1_C"):
    return {"built": built, "at": {"x": x, "y": y, "z": z}}


COURTYARD_LOG = {
    "iron_viaduct_plates": {"buffer": courtyard_actor(-540.0, 2351.0)},
    "iron_viaduct_rods": {"buffer": courtyard_actor(-516.0, 2351.0)},
    "iron_viaduct": {"buffer": courtyard_actor(-516.0, 2383.0)},
    "concrete_quarry": {"buffer": courtyard_actor(-804.9, 2089.5, 13.3)},
    "copper_pavilion": {"cableBuffer": courtyard_actor(-308.0, 2355.0, -17.0),
                        "wireBuffer": courtyard_actor(-332.0, 2371.0, -17.0)},
    "starter_supply": {"fuelContainers": [courtyard_actor(-800.0, 2179.0, -19.0)]},
}


class CourtyardLayoutTest(unittest.TestCase):
    """The revised wing stays clear of the Assembler's native clearance and pays for its real deck."""

    def test_budget_covers_the_native_deck_debit(self):
        self.assertEqual(campaign.COURTYARD_SHELL_COST,
                         {"Iron Plate": 30, "Concrete": 75, "Reinforced Iron Plate": 8, "Rotor": 4, "Cable": 10})
        self.assertEqual(campaign.COURTYARD_BUDGET["Iron Plate"], 81)
        self.assertEqual(campaign.COURTYARD_BUDGET["Concrete"], 76)
        self.assertGreaterEqual(campaign.COURTYARD_BUDGET["Iron Plate"],
                                campaign.COURTYARD_FIRST_ATTEMPT_BUDGET["Iron Plate"] + 1)

    def test_hopper_and_output_sit_outside_the_measured_clearance(self):
        hopper_x, hopper_y = campaign.COURTYARD_HOPPER
        output_x, output_y = campaign.COURTYARD_OUTPUT
        self.assertEqual(hopper_x, -564)  # in line with the west inlet
        self.assertLessEqual(hopper_y, 2373)  # refused from 2373.5 north
        self.assertEqual(output_x, -562)  # in line with the outlet
        self.assertGreaterEqual(output_y, 2400)  # refused at 2398 and south
        self.assertGreaterEqual(hopper_y - 2.5, 2368)  # on the deck

    def test_misaligned_ports_are_refused(self):
        assembler = {"at": {"x": -562.0, "y": 2387.0, "z": -37.0}}
        status = {"connections": [
            {"dir": "out", "cx": -562, "cy": 2392, "connected": False},
            {"dir": "in", "cx": -564, "cy": 2381, "connected": False},
            {"dir": "in", "cx": -560, "cy": 2381, "connected": False},
        ]}
        west, east, outlet = campaign.courtyard_ports(status, assembler)
        self.assertEqual((west["cx"], east["cx"], outlet["cy"]), (-564, -560, 2392))
        status["connections"][1]["cx"] = -566
        with self.assertRaisesRegex(campaign.McpError, "line up"):
            campaign.courtyard_ports(status, assembler)


class CourtyardRecoveryTest(unittest.TestCase):
    """Attempt 7418f345 stopped at its first hopper; the paid deck and Assembler are finished, not rebuilt."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.directory = pathlib.Path(directory.name)
        self.attempt_file = self.directory / "attempt.json"
        buffers = campaign.courtyard_buffers(Mock(log=COURTYARD_LOG))

        def take(item, count):
            actor = buffers[item]
            return {"tool": "transfer_machine_item", "args": {
                **actor["at"], "radius_m": 1, "slot": "storage", "item": item, "count": count, "to_machine": False,
            }, "result": {"machine": actor["built"], "item": item, "moved": count}}
        tiles = [{"tool": "build", "args": {
            "query": "Foundation (1\u202fm)", "x": x, "y": y, "z": -37.5, "flat_z": -37.5, "grid": 8,
        }, "result": {"built": "lightweight-instance", "at": {"x": float(x), "y": float(y), "z": -37.5},
                      "extraCostDeducted": 7}} for x, y in campaign.COURTYARD_DECK]
        self.attempt = {
            "id": "7418f345f89c46728c0659097617e6f3", "node": "courtyard_reinforced_plates", "worldId": 3,
            "recoverySave": "factory_first_before_courtyard_reinforced_plates_7418f345",
            "mutations": [
                {"tool": "save_game", "args": {"name": "factory_first_before_courtyard_reinforced_plates_7418f345"},
                 "result": {"ok": True}},
                take("Iron Plate", 70), take("Iron Rod", 46), take("Concrete", 76),
                take("Cable", 12), take("Wire", 28), take("Screws", 12),
                {"tool": "configure_machine", "args": {"x": -308, "y": 2372, "z": -17, "radius_m": 1, "standby": False},
                 "result": {"standby": False}},
                *tiles,
                {"tool": "build", "args": {"query": "Assembler", "x": -562, "y": 2387, "z": -36.99, "flat_z": -36.99},
                 "result": {"built": "Build_AssemblerMk1_C", "at": {"x": -562.0, "y": 2387.0, "z": -37.0},
                            "extraCostDeducted": 22}},
                {"tool": "build", "args": {"query": "Storage Container", "x": -568, "y": 2375, "z": -36.99,
                                           "flat_z": -36.99}},
            ],
        }
        campaign.write_json(self.attempt_file, self.attempt)
        self.inventory = {"Xeno-Zapper": 1, "Iron Plate": 40, "Iron Rod": 46, "Concrete": 1,
                          "Cable": 2, "Wire": 28, "Screws": 12}
        self.buildables = [{"class": "Build_AssemblerMk1_C", "x": -562, "y": 2387, "z": -36.99}]
        self.tiles = [{"cls": "Build_Foundation_8x1_01_C", "x": float(x), "y": float(y), "z": -37.5}
                      for x, y in campaign.COURTYARD_DECK]
        self.assembler = {"class": "Build_AssemblerMk1_C", "connections": [
            {"dir": "out", "cx": -562, "cy": 2392, "cz": -35.99, "connected": False},
            {"dir": "in", "cx": -564, "cy": 2381, "cz": -35.99, "connected": False},
            {"dir": "in", "cx": -560, "cy": 2381, "cz": -35.99, "connected": False},
        ]}
        self.cabler = {"class": "Build_ConstructorMk1_C", "isPaused": False, "recipe": "Recipe_Cable_C"}
        self.dry_valid = True
        self.player = {"x": -777, "y": 2227, "z": -19}
        self.run = Mock(log=COURTYARD_LOG, world_id=3)
        self.run.mutate.side_effect = lambda tool, args: {"moved": args["count"], "machine": "Build_StorageContainerMk1_C"}

        def storages(args):
            item = "Biomass" if args["near_x"] == -800.0 else "Iron Plate"
            return {"storages": [{"class": "Build_StorageContainerMk1_C", "items": [{"item": item, "count": 200}]}]}

        replies = {
            "get_player_state": lambda args: {"positionMeters": self.player},
            "find_buildables": lambda args: {"totalMatches": len(self.buildables), "items": self.buildables},
            "lightweight_list": lambda args: {"total": len(self.tiles), "items": self.tiles},
            "get_machine_status": lambda args: {"machines": [
                self.assembler if args["class"] == "Build_AssemblerMk1_C" else self.cabler]},
            "list_storages": storages,
            "build": lambda args: {"dryRun": args.get("dry_run"), "valid": self.dry_valid,
                                   "reasons": "FGCDInitializing (Initializing)"},
        }
        self.run.client.call.side_effect = lambda tool, args=None, **kwargs: replies[tool](args or {})
        self.marker = self.directory / "pavilion-standby.json"

    def reconcile(self, **options):
        with (patch.object(campaign, "inv_counts", side_effect=lambda client: dict(self.inventory)),
              patch.object(campaign, "pavilion_standby_marker", return_value=self.marker)):
            return campaign.reconcile_attempt(self.run, self.attempt, self.attempt_file, **options)

    def dry_runs(self):
        return [call.args[1] for call in self.run.client.call.call_args_list if call.args[0] == "build"]

    def test_check_only_validates_revised_placements_without_changes(self):
        held = self.attempt_file.read_bytes()
        evidence = self.reconcile(check_only=True)
        self.assertEqual(evidence["topUp"], {"Iron Plate": 11})
        self.assertEqual(evidence["heldWithdrawals"]["Iron Plate"], 70)
        self.assertEqual(len(self.dry_runs()), 4)
        self.assertTrue(all(args["dry_run"] is True for args in self.dry_runs()))
        self.assertEqual((self.dry_runs()[0]["x"], self.dry_runs()[0]["y"]), campaign.COURTYARD_HOPPER)
        self.run.mutate.assert_not_called()
        self.run.save.assert_not_called()
        self.run.record.assert_not_called()
        self.assertEqual(self.attempt_file.read_bytes(), held)

    def test_forward_recovery_tops_up_plates_and_finishes_without_rebuilding(self):
        finish = {"summary": "The first Courtyard wing delivered 1 Reinforced Iron Plate into storage",
                  "constructionCosts": {"Iron Plate": 43, "Iron Rod": 36, "Wire": 28, "Concrete": 1, "Cable": 2,
                                        "Screws": 0},
                  "screenshot": "screenshots/courtyard_reinforced_plates.jpg",
                  "save": "factory_first_courtyard_reinforced_plates"}
        with patch.object(campaign, "finish_courtyard_plates", return_value=dict(finish)) as finisher:
            outcome = self.reconcile()
        self.run.mutate.assert_called_once_with("transfer_machine_item", {
            "x": -540.0, "y": 2351.0, "z": -36.5, "radius_m": 1, "slot": "storage",
            "item": "Iron Plate", "count": 11, "to_machine": False,
        })
        assembler = finisher.call_args.args[1]
        self.assertEqual(assembler["built"], "Build_AssemblerMk1_C")
        self.assertEqual(outcome["constructionCosts"]["Iron Plate"], 73)
        self.assertEqual(outcome["constructionCosts"]["Concrete"], 76)
        self.assertEqual(outcome["withdrawals"]["Iron Plate"], 81)
        self.assertTrue(outcome["reconciled"])
        self.assertEqual(outcome["attemptId"], self.attempt["id"])
        self.run.viewport.assert_not_called()
        self.run.save.assert_not_called()
        self.run.record.assert_called_once_with("courtyard_reinforced_plates", outcome)
        self.assertEqual(self.run.attempt_file, self.attempt_file)
        self.assertFalse(self.attempt_file.exists())

    def assert_refused(self, message):
        with self.assertRaisesRegex(campaign.McpError, message):
            self.reconcile()
        self.assertTrue(self.attempt_file.exists())
        self.run.mutate.assert_not_called()
        self.run.save.assert_not_called()
        self.run.record.assert_not_called()

    def test_changed_holds_or_world_are_refused(self):
        def mutations(change):
            return lambda: change(self.attempt["mutations"])
        cases = {
            "second stop": (mutations(lambda m: m.append({"tool": "build", "args": {}})), "stopped at its first hopper"),
            "built hopper": (mutations(lambda m: m[-1].update(result={"built": "Build_StorageContainerMk1_C"})),
                             "refused hopper"),
            "no restart": (mutations(lambda m: m[7]["args"].update(standby=True)), "restart the Pavilion"),
            "moved tile": (mutations(lambda m: m[9]["args"].update(x=-580)), "deck tile"),
            "unpaid tile": (mutations(lambda m: m[9]["result"].update(extraCostDeducted=5)), "deck tile"),
            "foreign source": (mutations(lambda m: m[1]["args"].update(x=99.0)), "outside the recorded"),
            "unreplied withdrawal": (mutations(lambda m: m[2].pop("result")), "no native reply"),
            "player took plates": (lambda: self.inventory.update({"Iron Plate": 39}), "materials changed"),
            "extra buildable": (lambda: self.buildables.append({"class": "Build_StorageContainerMk1_C",
                                                                "x": -568, "y": 2375, "z": -36.99}),
                                "more or less than the held Assembler"),
            "missing tile": (lambda: self.tiles.pop(), "paid tiles"),
            "recipe set": (lambda: self.assembler.update(recipe="Recipe_IronPlateReinforced_C"), "already has"),
            "cable paused": (lambda: self.cabler.update(isPaused=True), "no longer released"),
            "standby marker": (lambda: self.marker.write_text("{}"), "no longer released"),
            "player in area": (lambda: self.player.update(x=-564, y=2388), "Yielding"),
            "clearance": (lambda: setattr(self, "dry_valid", False), "would refuse the revised"),
        }
        for label, (change, message) in cases.items():
            with self.subTest(label):
                self.setUp()
                change()
                campaign.write_json(self.attempt_file, self.attempt)
                self.assert_refused(message)

    def test_other_world_is_refused(self):
        self.run.world_id = 4
        self.assert_refused("world 4 is loaded")


COURTYARD_BATCH_LOG = {
    **COURTYARD_LOG,
    "courtyard_reinforced_plates": {
        "hopper": courtyard_actor(-564.0, 2372.0, -37.0),
        "buffer": courtyard_actor(-562.0, 2401.0, -37.0),
        "assembler": courtyard_actor(-562.0, 2387.0, -37.0, "Build_AssemblerMk1_C"),
    },
}


class CourtyardBatchReconcileTest(unittest.TestCase):
    """Attempt 0c5eecf5 fed its whole plate batch; the first output outlived the 90 s window."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.attempt_file = pathlib.Path(directory.name) / "attempt.json"
        self.attempt = self.held("bootstrap_courtyard_plates")
        campaign.write_json(self.attempt_file, self.attempt)
        self.outputs = [8]
        self.output_item = "Reinforced Iron Plate"
        self.hopper = []
        self.assembler = {"class": "Build_AssemblerMk1_C", "recipe": campaign.COURTYARD_RECIPE,
                          "isPaused": False, "hasPower": True, "isProducing": False,
                          "inputInventory": [], "outputInventory": []}
        self.run = Mock(log=COURTYARD_BATCH_LOG, world_id=3)
        self.run.viewport.return_value = "screenshots/courtyard_plate_batch.jpg"
        self.run.save.return_value = "factory_first_courtyard_plate_batch"

        def storages(args):
            if (args["near_x"], args["near_y"]) == (-562.0, 2401.0):
                count = self.outputs.pop(0) if len(self.outputs) > 1 else self.outputs[0]
                items = [{"item": self.output_item, "count": count}]
            else:
                items = self.hopper
            return {"storages": [{"class": "Build_StorageContainerMk1_C", "items": items}]}

        replies = {
            "list_storages": storages,
            "get_machine_status": lambda args: {"machines": [self.assembler]},
        }
        self.run.client.call.side_effect = lambda tool, args=None, **kwargs: replies[tool](args or {})

    @staticmethod
    def held(node):
        batch = campaign.COURTYARD_BATCHES[node]
        log = COURTYARD_BATCH_LOG
        sources = campaign.courtyard_buffers(Mock(log=log))
        hopper = log["courtyard_reinforced_plates"]["hopper"]
        attempt_id = "0c5eecf5e6c24dffb132342208ee3d9c"
        save = f"factory_first_before_{node}_{attempt_id[:8]}"
        mutations = [{"tool": "save_game", "args": {"name": save},
                      "result": {"ok": True, "saveName": save, "sessionName": campaign.SESSION}}]
        if batch.get("setRecipe"):
            mutations.append({"tool": "set_recipe", "args": {
                **log["courtyard_reinforced_plates"]["assembler"]["at"], "radius_m": 1, "recipe": batch["recipe"]},
                "result": {"recipeSet": True, "machine": "Build_AssemblerMk1_C", "recipe": batch["recipe"]}})
        player = 4
        for item, count in batch["feed"].items():
            mutations += [
                {"tool": "transfer_machine_item", "args": {
                    **sources[item]["at"], "radius_m": 1, "slot": "storage", "item": item, "count": count,
                    "to_machine": False},
                 "result": {"machine": "Build_StorageContainerMk1_C", "item": item, "requested": count,
                            "moved": count, "playerCount": player + count, "machineCount": 536}},
                {"tool": "transfer_machine_item", "args": {
                    **hopper["at"], "radius_m": 1, "slot": "storage", "item": item, "count": count},
                 "result": {"machine": "Build_StorageContainerMk1_C", "item": item, "requested": count,
                            "moved": count, "playerCount": player, "machineCount": count}},
            ]
            player = 0
        return {"id": attempt_id, "node": node, "worldId": 3, "recoverySave": save, "mutations": mutations}

    def reconcile(self, **options):
        with patch.object(campaign.time, "sleep"):
            return campaign.reconcile_attempt(self.run, self.attempt, self.attempt_file, **options)

    def assert_refused(self, message):
        with self.assertRaisesRegex(campaign.McpError, message):
            self.reconcile()
        self.assertTrue(self.attempt_file.exists())
        self.run.mutate.assert_not_called()
        self.run.save.assert_not_called()
        self.run.record.assert_not_called()

    def test_check_only_verifies_the_drained_batch_without_changes(self):
        held = self.attempt_file.read_bytes()
        evidence = self.reconcile(check_only=True)
        self.assertEqual(evidence["bufferAfter"], 8)
        self.assertEqual(evidence["inputs"], {"Iron Plate": 42, "Screws": 84})
        self.assertEqual(evidence["reconciledFrom"], self.attempt["id"])
        self.run.mutate.assert_not_called()
        self.run.save.assert_not_called()
        self.run.viewport.assert_not_called()
        self.run.record.assert_not_called()
        self.assertEqual(self.attempt_file.read_bytes(), held)

    def test_forward_receipt_records_the_batch_without_feeding_again(self):
        self.outputs = [7, 7, 8]  # The last plate is still on the output belt at first.
        outcome = self.reconcile()
        self.run.mutate.assert_not_called()
        self.run.save.assert_called_once_with("factory_first_courtyard_plate_batch")
        self.run.viewport.assert_called_once_with("courtyard_plate_batch")
        self.run.record.assert_called_once_with("bootstrap_courtyard_plates", outcome)
        self.assertTrue(outcome["reconciled"])
        self.assertEqual(outcome["attemptId"], self.attempt["id"])
        self.assertEqual((outcome["bufferBefore"], outcome["bufferAfter"], outcome["target"]), (1, 8, 8))
        self.assertFalse(self.attempt_file.exists())
        nodes = campaign.parse_capabilities(campaign.GRAPH)
        receipts = {node["id"]: {"session": campaign.SESSION} for node in nodes}
        receipts["bootstrap_courtyard_plates"]["attemptId"] = outcome["attemptId"]
        self.assertIsNone(campaign.campaign_status(nodes, receipts, self.attempt, False)["interruption"])

    def test_failed_receipt_save_can_be_retried(self):
        self.attempt["mutations"].append(
            {"tool": "save_game", "args": {"name": "factory_first_courtyard_plate_batch"}, "result": {"ok": True}})
        campaign.write_json(self.attempt_file, self.attempt)
        self.reconcile()
        self.run.record.assert_called_once()

    def test_a_real_failed_receipt_save_is_retried_without_feeding_again(self):
        fake = self.run.client
        replies = fake.call.side_effect
        saves = []

        def call(tool, args=None, **kwargs):
            if tool == "get_game_info":
                return {"sessionName": campaign.SESSION, "hasPawn": True, "inMainMenu": False, "worldId": 3}
            if tool == "save_game":
                saves.append(args["name"])
                if len(saves) == 1:
                    raise campaign.McpError("save timed out")
                return {"ok": True, "sessionName": campaign.SESSION}
            return replies(tool, args, **kwargs)
        fake.call.side_effect = call
        run = campaign.FactoryRun.__new__(campaign.FactoryRun)
        run.client, run.log, run.world_id = fake, COURTYARD_BATCH_LOG, 3
        run.unattended, run.player_pose, run.attempt, run.attempt_file = False, None, {}, None
        run.viewport = Mock(return_value="screenshots/courtyard_plate_batch.jpg")
        run.record = Mock()
        with self.assertRaisesRegex(campaign.McpError, "save timed out"):
            with patch.object(campaign.time, "sleep"):
                campaign.reconcile_attempt(run, self.attempt, self.attempt_file)
        held = campaign.read_json(self.attempt_file)
        self.assertEqual(held["mutations"][-1], {"tool": "save_game",
                                                  "args": {"name": "factory_first_courtyard_plate_batch"}})
        run.attempt, run.attempt_file = {}, None
        with patch.object(campaign.time, "sleep"):
            outcome = campaign.reconcile_attempt(run, held, self.attempt_file)
        self.assertEqual(saves, ["factory_first_courtyard_plate_batch"] * 2)
        run.record.assert_called_once_with("bootstrap_courtyard_plates", outcome)
        self.assertFalse(self.attempt_file.exists())
        tools = [call.args[0] for call in fake.call.call_args_list]
        self.assertNotIn("transfer_machine_item", tools)

    def test_rotor_batch_hold_with_its_recipe_switch_is_accepted(self):
        self.attempt = self.held("bootstrap_courtyard_rotors")
        campaign.write_json(self.attempt_file, self.attempt)
        self.outputs, self.output_item = [4], "Rotor"
        self.assembler["recipe"] = "Recipe_Rotor_C"
        evidence = self.reconcile(check_only=True)
        self.assertEqual(evidence["inputs"], {"Iron Rod": 20, "Screws": 100})
        self.assertEqual((evidence["bufferBefore"], evidence["bufferAfter"]), (0, 4))
        for change in ({"recipeSet": False}, {"recipe": campaign.COURTYARD_RECIPE},
                       {"machine": "Build_ConstructorMk1_C"}):
            with self.subTest(change):
                self.attempt = self.held("bootstrap_courtyard_rotors")
                self.attempt["mutations"][1]["result"].update(change)
                campaign.write_json(self.attempt_file, self.attempt)
                self.assert_refused("recipe switch")

    def test_changed_holds_or_unfinished_batches_are_refused(self):
        def reply(index, **change):
            return lambda: self.attempt["mutations"][index]["result"].update(change)
        cases = {
            "missing reply": (lambda: self.attempt["mutations"][2].pop("result"), "placing exactly 42"),
            "short withdrawal": (reply(1, moved=41), "moving exactly 42"),
            "other source": (reply(3, machine="Build_ConstructorMk1_C"), "moving exactly 84"),
            "player stock used": (reply(4, playerCount=1), "placing exactly 84"),
            "hopper not empty": (reply(2, machineCount=50), "placing exactly 42"),
            "failed recovery save": (reply(0, ok=False), "recovery save"),
            "other recovery save": (reply(0, saveName="factory_first_other"), "recovery save"),
            "stray hopper item": (lambda: setattr(self, "hopper", [{"item": "Iron Rod", "count": 1}]), "did not drain"),
            "partial feed": (lambda: self.attempt["mutations"].pop(), "not a complete Courtyard batch"),
            "extra change": (lambda: self.attempt["mutations"].append(
                {"tool": "build", "args": {"query": "Storage Container"}}), "not a complete Courtyard batch"),
            "moved source": (lambda: self.attempt["mutations"][1]["args"].update(x=-541.0),
                             "not a complete Courtyard batch"),
            "unexpected recipe": (lambda: self.attempt["mutations"].insert(1, {"tool": "set_recipe", "args": {}}),
                                  "not a complete Courtyard batch"),
            "too many plates": (lambda: setattr(self, "outputs", [9]), "more than the batch target"),
            "plates missing": (lambda: setattr(self, "outputs", [7]), "did not drain to 8"),
            "screws left": (lambda: setattr(self, "hopper", [{"item": "Screws", "count": 12}]), "did not drain"),
            "still producing": (lambda: self.assembler.update(isProducing=True), "did not drain"),
            "input left": (lambda: self.assembler.update(inputInventory=[{"item": "Screws", "count": 12}]),
                           "did not drain"),
            "recipe changed": (lambda: self.assembler.update(recipe="Recipe_Rotor_C"), "changed recipe"),
        }
        for label, (change, message) in cases.items():
            with self.subTest(label), patch.object(campaign, "COURTYARD_RECONCILE_WAIT", 0):
                self.setUp()
                change()
                campaign.write_json(self.attempt_file, self.attempt)
                self.assert_refused(message)

    def test_other_world_is_refused(self):
        self.run.world_id = 4
        self.assert_refused("world 4 is loaded")


class CourtyardBatchStartupTest(unittest.TestCase):
    def test_allowance_covers_a_mixed_belt_that_sends_every_screw_first(self):
        plates = campaign.COURTYARD_BATCHES["bootstrap_courtyard_plates"]
        rotors = campaign.COURTYARD_BATCHES["bootstrap_courtyard_rotors"]
        # Live: 126 items on one 60/min belt, so the first plate craft can start only after 84 Screws.
        plate_bound = campaign.courtyard_batch_allowance(plates["feed"], plates["recipe"], 7)
        self.assertEqual(plate_bound, 126 + 7 * 12 + 45)
        self.assertEqual(campaign.courtyard_batch_allowance(rotors["feed"], rotors["recipe"], 4), 120 + 4 * 15 + 45)
        # Screws first: the first craft can start at 90 s (84 Screws + 6 Plates) and the seventh ends at 174 s.
        self.assertGreaterEqual(plate_bound, 90 + 7 * 12 + campaign.COURTYARD_BATCH_TRANSIT_SECONDS)

    def test_batch_waits_for_the_drained_target_with_the_measured_allowance(self):
        run = Mock()
        run.work_unit.return_value = nullcontext()
        run.mutate.side_effect = lambda tool, args: {
            "machine": "Build_StorageContainerMk1_C", "moved": args["count"],
            "playerCount": args["count"] if args.get("to_machine") is False else 0,
        }
        courtyard = COURTYARD_BATCH_LOG["courtyard_reinforced_plates"]
        sources = campaign.courtyard_buffers(Mock(log=COURTYARD_BATCH_LOG))
        feed = {"Iron Plate": 42, "Screws": 84}
        plan = courtyard, sources, feed, "Reinforced Iron Plate", 1, 8
        with patch.object(campaign, "verify_courtyard_batch", return_value=8) as verify:
            receipt = campaign.bootstrap_courtyard_plates(run, plan)
        verify.assert_called_once_with(run, courtyard, feed, "Reinforced Iron Plate", 8,
                                       campaign.COURTYARD_RECIPE, 255)
        self.assertEqual((receipt["bufferAfter"], receipt["allowanceSeconds"]), (8, 255))
        run.save.assert_called_once_with("factory_first_courtyard_plate_batch")
        self.assertEqual(len(run.mutate.call_args_list), 4)
