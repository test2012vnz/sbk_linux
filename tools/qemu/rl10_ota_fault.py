"""Bounded host-side WAN fault injection for the RL10 isolated QEMU lab."""
import json
import os
import socket
import time


class WanFault:
    def __init__(self, output, prefix, mode, disks, cold_index):
        if mode not in ('install', 'trial', 'fallback') or mode == 'fallback' and cold_index not in (2, 3, 4, 5):
            raise ValueError('explicit RL10 QEMU fault mode required')
        self.mode = mode
        self.expected_slot = 'A' if cold_index == 5 else 'B'
        self.prefix = prefix
        self.path = output / (prefix + '-rl10-qmp.sock')
        self.evidence = output / (prefix + '-rl10-wan.json')
        if len(os.fsencode(self.path)) > 100 or self.path.exists() or self.evidence.exists():
            raise ValueError('fresh bounded local QMP paths required')
        self.disk = 'disk' + str(next(i for i, row in enumerate(disks) if row['name'] == 'B'))
        self.socket = None
        self.reader = None
        self.command_id = 0
        self.anchor = None
        self.cut = None
        self.terminal = None
        self.poll_at = 0
        self.started = time.monotonic_ns()

    def read(self):
        data = self.reader.readline(65536)
        if not data.endswith(b'\n'):
            raise ValueError('bounded local QMP message required')
        return json.loads(data)

    def execute(self, command, **arguments):
        if self.socket is None:
            deadline = time.monotonic() + 3
            self.socket = socket.socket(socket.AF_UNIX)
            self.socket.settimeout(0.5)
            while True:
                try:
                    self.socket.connect(str(self.path))
                    break
                except (FileNotFoundError, ConnectionRefusedError):
                    if time.monotonic() >= deadline:
                        raise
                    time.sleep(0.02)
            self.reader = self.socket.makefile('rb')
            if 'QMP' not in self.read():
                raise ValueError('expected QMP greeting')
            self.execute('qmp_capabilities')
        self.command_id += 1
        request = {'execute': command, 'arguments': arguments, 'id': self.command_id}
        self.socket.sendall(json.dumps(request).encode() + b'\n')
        for _ in range(64):
            response = self.read()
            if 'event' in response:
                self.qmp_event(response)
                continue
            if response.get('id') != self.command_id or 'return' not in response:
                raise ValueError('QMP did not acknowledge ' + command)
            return response['return']
        raise ValueError('QMP response event budget exhausted')

    def qmp_event(self, response):
        pass

    def disk_writes(self):
        rows = [row['stats'] for row in self.execute('query-blockstats') if row.get('device') == self.disk]
        if len(rows) != 1:
            raise ValueError('inactive QEMU disk stats missing')
        return rows[0]['wr_bytes']

    def cut_link(self, **observed):
        reply = self.execute('set_link', name='rl10-wan', up=False)
        if reply != {}:
            raise ValueError('QEMU WAN down reply mismatch')
        self.cut = {'command': 'set_link', 'device': 'rl10-wan', 'up': False, 'reply': reply,
                    'host_elapsed_ns': time.monotonic_ns() - self.started, **observed}

    def event(self, item):
        name = item.get('event')
        if self.mode == 'install':
            if name == 'config_cow_phase_started' and item.get('phase') == 'install':
                if self.anchor is not None or item.get('job') != 'b' * 32:
                    raise ValueError('unexpected RL10 install phase')
                self.anchor = {'job': item['job'], 'generation': 1, 'device': self.disk,
                               'writes_before_install': self.disk_writes()}
            elif name == 'config_cow_phase_completed' and item.get('phase') == 'install':
                if self.cut is None:
                    raise ValueError('install completed before the required in-flight WAN fault')
                self.terminal = {'event': name, 'phase': 'install', 'job': item.get('job'),
                                 'writes_at_completion': self.disk_writes()}
        elif name == 'uboot_native_source':
            if self.anchor is not None or item.get('slot') != self.expected_slot:
                raise ValueError('unexpected RL10 boot slot for WAN fault')
            self.anchor = {'event': name, 'boot': item['boot'], 'slot': self.expected_slot}
            self.cut_link(trigger='actual_slot_boot')
        elif name in ('rl09_cow_target_healthy', 'rl09_cow_fault_boot', 'rl09_cow_fallback_healthy'):
            if self.cut is None:
                raise ValueError('boot outcome occurred before the required WAN fault')
            self.terminal = {'event': name, 'boot': item.get('boot'), 'slot': item.get('slot')}

    def poll(self):
        if self.mode != 'install' or self.anchor is None or self.cut is not None or time.monotonic() < self.poll_at:
            return
        self.poll_at = time.monotonic() + 0.05
        observed = self.disk_writes()
        if observed > self.anchor['writes_before_install']:
            self.cut_link(trigger='inactive_slot_write_in_progress', writes_at_cut=observed)

    def require_result(self):
        if self.cut is None or self.terminal is None:
            raise ValueError('actual WAN cut and observed terminal event required')
        if self.mode == 'install' and (self.terminal['job'] != self.anchor['job'] or
                not self.anchor['writes_before_install'] < self.cut['writes_at_cut'] < self.terminal['writes_at_completion']):
            raise ValueError('WAN cut must split actual inactive slot writes on the same job')

    def close(self):
        if self.reader is not None:
            self.reader.close()
        if self.socket is not None:
            self.socket.close()
        if self.path.is_socket():
            self.path.unlink()
        with self.evidence.open('x') as out:
            json.dump({'mode': self.mode, 'boot_attempt': self.prefix, 'anchor': self.anchor,
                       'cut': self.cut, 'terminal': self.terminal, 'link_restored': False}, out, indent=2)
            out.write('\n')


class CloudFault:
    """Turn off only the lab receiver and witness an independent live WAN peer."""

    def __init__(self, output, prefix, lab):
        self.evidence = output / (prefix + '-rl10-cloud.json')
        self.lab = lab
        self.boot = self.ready = self.outage = self.terminal = None

    def poll(self):
        pass

    def event(self, item):
        name = item.get('event')
        if name == 'uboot_native_source':
            if self.boot is not None or item['slot'] != 'B':
                raise ValueError('Cloud outage needs one actual B boot')
            self.boot = item['boot']
        elif name in ('rl10_cloud_ready', 'rl10_cloud_unreachable'):
            binding = {key: item[key] for key in ('boot', 'slot', 'job', 'id')}
            if not self.boot or item['boot'] != self.boot or item['slot'] != 'B' or item['job'] != 'b'*32:
                raise ValueError('Cloud outage proof belongs to a different trial')
            if name == 'rl10_cloud_ready':
                if self.ready is not None:
                    raise ValueError('duplicate Cloud outage preimage')
                self.lab.stop_cloud(binding)
                self.ready = binding
            else:
                if self.outage is not None or binding != self.ready or item.get('wan_control_tls') is not True:
                    raise ValueError('Cloud transport loss lacks a live WAN control')
                self.outage = binding
        elif name == 'rl09_cow_target_healthy':
            if self.outage is None or self.terminal is not None or item['boot'] != self.boot or item['slot'] != 'B':
                raise ValueError('Cloud outage must precede confirmation on the same boot')
            self.terminal = {'boot': item['boot'], 'slot': item['slot'], 'operation': item['operation']}

    def require_result(self):
        if self.terminal is None or not self.lab.cloud_stopped:
            raise ValueError('Cloud transport outage and subsequent B confirmation required')

    def close(self):
        with self.evidence.open('x') as stream:
            json.dump({'positive': self.ready, 'receiver_stopped': self.lab.cloud_stopped,
                       'unreachable_with_control_tls': self.outage, 'confirmed': self.terminal}, stream, indent=2)
            stream.write('\n')


class ReportingFault(WanFault):
    def __init__(self, output, prefix, disks, mode):
        super().__init__(output, prefix, 'trial', disks, None)
        if mode not in ('outage', 'recover'):
            raise ValueError('explicit reporting WAN stage required')
        self.mode = mode
        self.evidence = output / (prefix + '-rl10-reporting.json')
        if self.evidence.exists():
            raise ValueError('fresh reporting fault evidence required')
        self.links = []
        self.boot = None
        self.begin = None
        self.lost = []
        self.acks = []

    def set_link(self, up):
        if self.execute('set_link', name='rl10-wan', up=up) != {}:
            raise ValueError('reporting WAN link change rejected')
        self.links.append(up)

    def event(self, item):
        name = item['event']
        if name == 'uboot_native_source':
            if self.boot is not None:
                raise ValueError('one actual boot per reporting fault step')
            self.boot = item['boot']
            self.set_link(False)
        elif name.startswith('rl10_reporting_'):
            if self.boot != item.get('boot'):
                raise ValueError('reporting event belongs to another boot')
            if name == 'rl10_reporting_begin':
                if self.begin is not None or self.boot is None or item['mode'] != self.mode:
                    raise ValueError('invalid reporting begin event')
                self.begin = item
                if self.mode == 'recover':
                    self.set_link(True)
            elif name == 'rl10_reporting_transport_lost':
                self.lost.append(item)
            elif name == 'rl10_reporting_acked':
                self.acks.append(item)
            elif name == 'rl10_reporting_finished':
                self.terminal = item

    def poll(self):
        pass

    def require_result(self):
        if self.begin is None or self.terminal is None or self.terminal['mode'] != self.mode:
            raise ValueError('missing observed reporting result')
        ids = self.begin['pending']
        if not ids or len(set(ids)) != len(ids) or len(ids) > 3:
            raise ValueError('invalid reporting pending list')
        if self.mode == 'outage':
            valid = (self.links == [False] and not self.acks and self.terminal['pending'] == len(ids)
                     and [row['id'] for row in self.lost] == ids)
        else:
            valid = (self.links == [False, True] and self.terminal['pending'] == 0
                     and [row['id'] for row in self.acks] == ids)
        if not valid:
            raise ValueError('reporting WAN did not reach the required state')

    def close(self):
        if self.reader is not None:
            self.reader.close()
        if self.socket is not None:
            self.socket.close()
        if self.path.is_socket():
            self.path.unlink()
        with self.evidence.open('x') as out:
            json.dump(dict(boot=self.boot, mode=self.mode, links=self.links, begin=self.begin,
                           lost=self.lost, acks=self.acks, terminal=self.terminal), out, indent=2)
            out.write('\n')


class IngressReset(WanFault):
    def __init__(self, output, prefix, disks, route):
        super().__init__(output, prefix, 'trial', disks, None)
        if route not in ('https', 'web'):
            raise ValueError('explicit T04 transport required')
        self.mode = route
        self.evidence = output / (prefix + '-rl10-reset.json')
        if self.evidence.exists():
            raise ValueError('fresh ingress reset evidence required')
        self.boots = []
        self.resets = []

    def qmp_event(self, response):
        if response['event'] == 'RESET':
            self.resets.append(response)

    def event(self, item):
        name = item.get('event')
        if name == 'uboot_native_source':
            if item.get('slot') != 'A' or len(self.boots) >= 2 or item['boot'] in self.boots:
                raise ValueError('T04 expects two distinct boots of the same source slot')
            if self.boots:
                self.execute('query-status')
                if len(self.resets) != 1:
                    raise ValueError('T04 second boot lacks one QMP reset event')
            self.boots.append(item['boot'])
        elif name == 'rl10_ingress_partial':
            if (len(self.boots) != 1 or self.anchor is not None or item.get('route') != self.mode or
                    item['boot'] != self.boots[0] or item.get('ready') is not False or
                    not 0 < item['received_bytes'] < item['bundle_bytes']):
                raise ValueError('T04 reset requires an actual partial write in the first boot')
            self.anchor = item
            reply = self.execute('system_reset')
            if reply != {}:
                raise ValueError('T04 reset rejected')
            self.cut = {'command': 'system_reset', 'reply': reply}
        elif name == 'rl10_ingress_recovered':
            if (len(self.boots) != 2 or self.terminal is not None or item.get('route') != self.mode or
                    item['boot'] != self.boots[1] or self.anchor is None or
                    any(item[k] != self.anchor[k] for k in ('route', 'job', 'bundle_sha256', 'bundle_bytes'))):
                raise ValueError('T04 retry has different identity or boot')
            self.terminal = item

    def poll(self):
        pass

    def require_result(self):
        if (len(self.boots) != 2 or len(self.resets) != 1 or self.cut is None or self.terminal is None or
                self.terminal.get('interrupted_state') != 'transfer_interrupted' or
                self.terminal.get('partial_removed') is not True or
                self.terminal.get('retry_exact') is not True or self.terminal.get('retry_offset') != 0):
            raise ValueError('T04 missing reset, old job outcome or full retry evidence')

    def close(self):
        if self.reader is not None:
            self.reader.close()
        if self.socket is not None:
            self.socket.close()
        if self.path.is_socket():
            self.path.unlink()
        with self.evidence.open('x') as out:
            json.dump(dict(route=self.mode, boots=self.boots, anchor=self.anchor, cut=self.cut,
                           resets=self.resets, terminal=self.terminal), out, indent=2)
            out.write('\n')
