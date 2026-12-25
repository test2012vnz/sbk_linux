"""Native checks for the opt-in LAB fault witnesses."""
import hashlib
from http.client import RemoteDisconnected
from pathlib import Path
import runpy
import subprocess
import sys
import unittest
from unittest.mock import Mock

REPO = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(REPO/'tests/integration'), str(REPO/'tools/qemu')]
from gateway_ota_trial_faults import cloud_install_ack, stopped_runtime
from rl10_ota_fault import CloudFault


class RuntimeStop(unittest.TestCase):
    @unittest.skipUnless(sys.platform == 'linux', 'Linux PID namespace and pidfd required')
    def test_signal_stops_only_the_selected_child_and_resumes_on_exit(self):
        script = 'sleep 60 &\nprintf "%s\\n" "$!"\nwait'
        with subprocess.Popen(['/bin/sh', '-c', script], stdout=subprocess.PIPE, text=True) as supervisor:
            pid = int(supervisor.stdout.readline())
            child_status = Path('/proc')/str(pid)/'status'
            gateway = Mock(child=supervisor)
            gateway.health.return_value = {'trial_candidate': False}
            gateway.wait.side_effect = [
                {'runtime': {'pid': pid}},
                {'runtime': {'pid': pid, 'health': {'state': 'unavailable'}, 'ready': True}},
            ]
            original_wait = gateway.wait.side_effect

            def wait(predicate, *, timeout):
                if timeout == 10:
                    import time
                    deadline = time.monotonic() + 2
                    while '\nState:\tT' not in child_status.read_text() and time.monotonic() < deadline:
                        time.sleep(0.01)
                row = next(original_wait)
                if timeout == 10:
                    self.assertTrue(predicate(row))
                return row

            gateway.wait.side_effect = wait
            try:
                self.assertEqual(stopped_runtime(gateway)['runtime_pid'], pid)
                self.assertNotIn('\nState:\tT', child_status.read_text())
                gateway.wait.side_effect = [{'runtime': {'pid': supervisor.pid}}]
                with self.assertRaisesRegex(ValueError, 'not a child'):
                    stopped_runtime(gateway)
            finally:
                import os
                import signal
                os.kill(pid, signal.SIGTERM)
                supervisor.wait(timeout=3)


class RuntimeWitness(unittest.TestCase):
    def test_false_or_unbound_fault_is_rejected(self):
        runner = runpy.run_path(str(REPO/'tools/qemu/run-rl09-cow-lab.py'))
        verify = runner['validate_runtime_stall']
        sector = b'actual sector'
        row = {'runtime_pid': 2, 'runtime_health': 'unavailable', 'runtime_stopped': True,
               'trial_candidate': False, 'candidate_before_fault': True, 'production_admission': False,
               'sector_sha256': hashlib.sha256(sector).hexdigest(), 'a_left': 2, 'b_left': 0}
        counters = {'BOOT_A_LEFT': '2', 'BOOT_B_LEFT': '0'}
        verify(row, sector, counters)
        for key, invalid in (('runtime_pid', True), ('runtime_stopped', False), ('trial_candidate', True),
                             ('runtime_health', 'healthy'), ('sector_sha256', '0'*64), ('b_left', 2)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                verify(dict(row, **{key: invalid}), sector, counters)


class CloudWitness(unittest.TestCase):
    def test_positive_control_retries_only_the_expected_lost_ack(self):
        send = Mock(side_effect=[RemoteDisconnected(), {'id': 'a', 'committed': True}])
        cloud_install_ack(send, 'a')
        self.assertEqual(send.call_count, 2)
        send = Mock(return_value={'id': 'b', 'committed': True})
        with self.assertRaises(ValueError):
            cloud_install_ack(send, 'a')
        send.assert_called_once_with()

    def test_confirmation_requires_checked_outage_on_the_same_boot(self):
        lab = Mock(cloud_stopped=True)
        fault = CloudFault(Path('/var/tmp'), 'test', lab)
        boot = 'a'*32
        ready = {'event': 'rl10_cloud_ready', 'boot': boot, 'slot': 'B', 'job': 'b'*32, 'id': 'c'*64}
        fault.event({'event': 'uboot_native_source', 'boot': boot, 'slot': 'B'})
        fault.event(ready)
        lab.stop_cloud.assert_called_once()
        unreachable = dict(ready, event='rl10_cloud_unreachable', wan_control_tls=False)
        confirmed = {'event': 'rl09_cow_target_healthy', 'boot': boot, 'slot': 'B', 'operation': 'd'*32}
        with self.assertRaisesRegex(ValueError, 'same boot'):
            fault.event(confirmed)
        with self.assertRaisesRegex(ValueError, 'live WAN'):
            fault.event(unreachable)
        with self.assertRaisesRegex(ValueError, 'different trial'):
            fault.event(dict(unreachable, boot='e'*32, wan_control_tls=True))
        fault.event(dict(unreachable, wan_control_tls=True))
        fault.event(confirmed)
        fault.require_result()


class B1DependencyWitness(unittest.TestCase):
    def test_faults_require_bound_independent_controls_and_one_second_root_receipt(self):
        runner = runpy.run_path(str(REPO/'tools/qemu/run-rl09-cow-lab.py'))
        verify = runner['validate_t08_dependency']
        boot = 'a'*32
        job = 'b'*32
        operation = 'c'*32
        profile = 'd'*64
        startup = {'boot':boot, 'rl10_polling_profile_sha256':profile}
        healthy = {'boot':boot, 'operation':operation, 'root_result':{
            'issued_ms':5, 'deadline_ms':1005, 'effect_dispatches':1}}
        installed = {'job':job}
        for mode, fault, quality, invalid in (
            ('vpn', {'esp_packets':[1,2], 'peer_states_removed':True, 'protected_path_down':True,
                     'underlay_reachable':True, 'wan_reachable':True}, 0, {'esp_packets':[0,2]}),
            ('modbus', {'peer':'optional_modbus_pcs', 'peer_exited':True, 'production_quality':0x80,
                        'trial_candidate':True}, 0x80, {'production_quality':0}),
        ):
            binding = {'boot':boot, 'job':job, 'slot':'B', 'dependency':mode}
            outage = dict(binding, polling_profile_sha256=profile, **fault)
            lan = dict(binding, operation=operation, pcc_kw=2.5, pcc_quality=0, production_quality=quality)
            self.assertEqual(verify(mode,outage,lan,startup,healthy,installed)['root_deadline_ms'], 1000)
            for change in (invalid, {'boot':'f'*32}, {'polling_profile_sha256':'e'*64}):
                with self.subTest(mode=mode, change=change), self.assertRaises(ValueError):
                    verify(mode,outage | change,lan,startup,healthy,installed)
            with self.assertRaises(ValueError):
                verify(mode,outage,lan,startup,healthy | {'root_result':{
                    'issued_ms':5, 'deadline_ms':1006, 'effect_dispatches':1}},installed)


if __name__ == '__main__':
    unittest.main()
