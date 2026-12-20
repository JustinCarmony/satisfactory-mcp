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
        self.assertEqual(status["waitingFor"]["iron_viaduct"], ["iron_viaduct_plates"])
        self.receipts["iron_viaduct_plates"] = {"session": campaign.SESSION}
        status = campaign.campaign_status(self.nodes, self.receipts, {}, False)
        self.assertIsNone(status["next"])
        self.assertEqual(status["readyForImplementation"], ["iron_viaduct"])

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
